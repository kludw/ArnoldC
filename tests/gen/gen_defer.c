/* gen_defer.c - random defer / goto / early-exit programs with an
 * independent oracle (REWRITE_PLAN §8 M7, M7 decision (k); `make
 * gen-defer N= SEED=`).
 *
 * Usage:
 *   gen_defer --seed S --count N --out DIR [--per-prog K] [--start I]
 *             [--arnoldc PATH] [--cc CC] [--strict-c] [--jobs J]
 *             [--timeout SECS] [--max-show M] [--modes LIST] [--quiet]
 *
 * N random FUNCTIONS, K per program (default 10). Program index i (0-based,
 * from --start) depends only on (seed, i, K), so a failing program is
 * rerun alone with `--start i --count K`. Each program DIR/pNNNNNN/ holds
 * prog.arnoldc, expected.out (exact stdout), expected.exit and expected.err
 * (lines that stderr must contain; empty: stderr must be empty).
 *
 * THE PROGRAM MODEL. Every function f<k>(a: i32) GIVE THESE PEOPLE AIR i32
 * declares, at the top of its body, four i32 locals v0..v3 (v0 = a), the
 * while-loop counters w<n> and the backward-goto counters b<n> (so no goto
 * ever skips a local declaration: decision (g)), and STAY HERE statics
 * s<n>; then a random body of nested statements:
 *   prints `TALK TO THE HAND "p<id> ", v` of any variable in scope;
 *   assignments (`v HERE IS MY INVITATION (u + k) % 1000`, `v GET UP k`,
 *   IT'S TURBO TIME) of locals, the global g and statics;
 *   REMEMBER WHEN I SAID I'D KILL YOU LAST of a print of a variable (so the
 *   value AT EXIT is printed: exit-time evaluation), an increment of a
 *   local / g / a static, a call note(id, v) (which prints and bumps g),
 *   or a passing TRUST ME;
 *   if / else; STICK AROUND w < n ONE MORE REP w GET UP 1 (after `w = 0`);
 *   counting TWO WEEKS i: i32 FROM 0 UNTIL n; TWO WEEKS x IN arr and
 *   TWO WEEKS j, x IN arr over global arrays; switches on v % 3 with
 *   multi-value cases and an optional default; loop labels (LET'S PARTY);
 *   GET OUT / DON'T DISTURB plain and labelled (also from inside a switch
 *   and across several loops); labels (`LET'S PARTY L<id>` followed by a
 *   print of "L<id>") and gotos to them: forward ones only where the jump
 *   skips no defer of the label's block (E0514), backward ones guarded by
 *   `b < 2` so every program terminates, gotos to labelled loops (which
 *   restart the loop at its header); early I'LL BE BACK of v + k from any
 *   depth; STAY HERE statics also inside loop bodies; passing TRUST ME.
 *   The LAST function of some programs also holds a terminal statement: I
 *   WON'T BE BACK code, a panic statement or a TRUST ME that may fail;
 *   main calls it last. main registers a defer of its own first.
 *
 * THE ORACLE is this file's own interpreter of that model (never the
 * compiler's lowering): blocks keep their registered defers with their
 * positions; leaving a block by any route (its end, a return - whose value
 * is computed FIRST -, a break / continue, a goto to a label outside it)
 * runs them last-first; a goto to a label of the same block runs, when it
 * jumps backwards, the defers registered at or after the label's position;
 * an exit or a panic stops at once (no defers, decision (b)). The expected
 * stdout, exit status and panic message (with its file:line:col) come from
 * that interpretation.
 *
 * Each program is compiled and run once per MODE (--modes, default
 * "O0,O2": `-O0 --checked` and `-O2 --unchecked`; also "O1"), output and
 * exit status compared byte for byte, stderr checked for the expected
 * lines. With --strict-c the C of the first mode (--keep-c) must also pass
 * `CC -std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -fwrapv
 * -fno-strict-aliasing <builtin-redeclaration flag> -c`.
 *
 * Self-contained C11 (POSIX for fork / exec); no mutable globals.
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------------ */
/* Utilities                                                                */
/* ------------------------------------------------------------------------ */

typedef struct Buf {
    char *d;
    size_t n, cap;
} Buf;

static void die(const char *fmt, ...) {
    va_list ap;
    fputs("gen_defer: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(2);
}

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) die("out of memory");
    return p;
}

static void *xcalloc(size_t n, size_t sz) {
    void *p = calloc(n ? n : 1, sz ? sz : 1);
    if (!p) die("out of memory");
    return p;
}

static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) die("out of memory");
    return p;
}

static void bput(Buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 256;
        while (c < b->n + n + 1) c *= 2;
        b->d = xrealloc(b->d, c);
        b->cap = c;
    }
    memcpy(b->d + b->n, s, n);
    b->n += n;
    b->d[b->n] = '\0';
}

static void bputs(Buf *b, const char *s) { bput(b, s, strlen(s)); }

static void bprintf(Buf *b, const char *fmt, ...) {
    char tmp[1024];
    int n;
    va_list ap;
    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) die("vsnprintf failed");
    if ((size_t)n < sizeof tmp) {
        bput(b, tmp, (size_t)n);
    } else {
        char *big = xmalloc((size_t)n + 1);
        va_start(ap, fmt);
        vsnprintf(big, (size_t)n + 1, fmt, ap);
        va_end(ap);
        bput(b, big, (size_t)n);
        free(big);
    }
}

static void bfree(Buf *b) {
    free(b->d);
    b->d = NULL;
    b->n = b->cap = 0;
}

static bool write_file(const char *path, const Buf *b) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    if (b->n && fwrite(b->d, 1, b->n, f) != b->n) {
        fclose(f);
        return false;
    }
    return fclose(f) == 0;
}

static bool read_file(const char *path, Buf *out) {
    FILE *f = fopen(path, "rb");
    char tmp[8192];
    size_t k;
    out->n = 0;
    if (!f) return false;
    while ((k = fread(tmp, 1, sizeof tmp, f)) > 0) bput(out, tmp, k);
    fclose(f);
    if (!out->d) bput(out, "", 0);
    return true;
}

static char *pathf(const char *fmt, ...) {
    char tmp[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    return strcpy(xmalloc(strlen(tmp) + 1), tmp);
}

static char *xstrdup(const char *s) { return strcpy(xmalloc(strlen(s) + 1), s); }

/* splitmix64 */
typedef struct Rng {
    uint64_t s;
} Rng;

static uint64_t rng_next(Rng *r) {
    uint64_t z = (r->s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static int below(Rng *r, int n) { return n > 0 ? (int)(rng_next(r) % (uint64_t)n) : 0; }
static bool pct(Rng *r, int p) { return below(r, 100) < p; }

/* ------------------------------------------------------------------------ */
/* The program model                                                        */
/* ------------------------------------------------------------------------ */

enum { MAXV = 64, NLOCALS = 4, MAXSTATIC = 256, NARRS = 2 };

/* variable kinds: frame slots (locals, loop variables, counters) or
 * program storage (g, statics) */
typedef enum VarKind { VK_LOCAL, VK_G, VK_STATIC, VK_LOOPI, VK_LOOPX, VK_LOOPJ, VK_W, VK_B } VarKind;

typedef struct Var {
    VarKind kind;
    int slot; /* frame slot, or static index for VK_STATIC */
    char name[16];
} Var;

typedef enum ExprOp { X_VAR, X_ADDMOD, X_EQMOD, X_GT, X_LT, X_GE } ExprOp;

typedef struct Expr {
    ExprOp op;
    int var; /* index into Func.vars */
    int k, m;
} Expr;

typedef enum StmtKind {
    S_PRINT,    /* TALK TO THE HAND "p<id> ", var */
    S_SET,      /* var HERE IS MY INVITATION (src + k) % 1000 */
    S_ADD,      /* var GET UP k */
    S_INC,      /* IT'S TURBO TIME var */
    S_NOTE,     /* DO IT NOW note(id, var) */
    S_ASSERT,   /* TRUST ME var >= 0 (always holds) */
    S_DEFER,    /* REMEMBER WHEN I SAID I'D KILL YOU LAST <body> */
    S_IF,       /* cond, a, b (b may be NULL) */
    S_WHILE,    /* STICK AROUND w < n ONE MORE REP w GET UP 1 (a S_RESET precedes it) */
    S_RESET,    /* w HERE IS MY INVITATION 0 */
    S_COUNT,    /* TWO WEEKS i: i32 FROM 0 UNTIL n */
    S_FORIN,    /* TWO WEEKS [j, ]x IN arr */
    S_SWITCH,   /* WHO IS YOUR DADDY ... var % 3 */
    S_BREAK,    /* GET OUT [label] */
    S_CONT,     /* DON'T DISTURB MY FRIEND HE'S DEAD TIRED [label] */
    S_GOTO,     /* SEE YOU AT THE PARTY L<target> (guarded when backward) */
    S_LABEL,    /* LET'S PARTY L<id> + TALK TO THE HAND "L<id>" */
    S_RETURN,   /* I'LL BE BACK var + k */
    S_STATIC,   /* STAY HERE HEY CHRISTMAS TREE s<n>: i32 YOU SET US UP k (no run-time effect) */
    S_EXIT,     /* I WON'T BE BACK k */
    S_PANIC,    /* WHAT THE FUCK DID I DO WRONG "boom<id>" */
    S_TRY       /* TRUST ME var < k, "a<id>" (may fail) */
} StmtKind;

typedef struct Block Block;

typedef struct Stmt {
    StmtKind kind;
    int id;
    int var, src, k;
    Expr cond;
    Block *a, *b;
    struct Stmt *body;     /* S_DEFER */
    /* loops */
    int loop_id, label_id; /* label_id 0: unlabelled */
    int ivar, xvar, jvar, wvar, n, arr;
    /* switch */
    int ncases;
    Block **cases;
    int *masks; /* bit v: selector value v (0..2) */
    Block *deflt;
    /* break / continue: target loop; labelled */
    int target;
    bool labelled;
    /* goto */
    int bvar; /* >= 0: backward, guarded by vars[bvar] < 2 */
    /* emitted position (terminal statements) */
    int line, col;
} Stmt;

struct Block {
    Stmt **s;
    int n, cap;
};

typedef struct Func {
    int index;
    Var vars[MAXV];
    int nvars;
    int nslots;
    int first_static, nstatics; /* this function's statics (program indices) */
    Block *body;
    int arg; /* main passes this */
    bool terminal;
} Func;

typedef struct Prog {
    Func *funcs;
    int nfuncs;
    int static_init[MAXSTATIC];
    int nstatics;
    int arr[NARRS][4];
    int arrlen[NARRS];
    int next_id;
    int calls[64]; /* main's call sequence (function indices) */
    int ncalls;
    /* every allocation, for free_prog */
    void **allocs;
    size_t nallocs, capallocs;
} Prog;

static void *palloc(Prog *p, size_t n) {
    void *q = xcalloc(1, n);
    if (p->nallocs == p->capallocs) {
        p->capallocs = p->capallocs ? p->capallocs * 2 : 256;
        p->allocs = xrealloc(p->allocs, p->capallocs * sizeof *p->allocs);
    }
    p->allocs[p->nallocs++] = q;
    return q;
}

static void free_prog(Prog *p) {
    size_t i;
    for (i = 0; i < p->nallocs; i++) free(p->allocs[i]);
    free(p->allocs);
    free(p->funcs);
}

static Block *new_block(Prog *p) { return palloc(p, sizeof(Block)); }

static void block_add(Prog *p, Block *b, Stmt *s) {
    if (b->n == b->cap) {
        int c = b->cap ? b->cap * 2 : 8;
        Stmt **ns = palloc(p, (size_t)c * sizeof *ns);
        if (b->n) memcpy(ns, b->s, (size_t)b->n * sizeof *ns);
        b->s = ns;
        b->cap = c;
    }
    b->s[b->n++] = s;
}

static Stmt *new_stmt(Prog *p, StmtKind k) {
    Stmt *s = palloc(p, sizeof(Stmt));
    s->kind = k;
    s->id = ++p->next_id;
    s->bvar = -1;
    s->var = s->src = -1;
    return s;
}

static int add_var(Func *f, VarKind kind, const char *prefix, int n) {
    Var *v;
    if (f->nvars >= MAXV) return -1;
    v = &f->vars[f->nvars];
    v->kind = kind;
    snprintf(v->name, sizeof v->name, "%s%d", prefix, n);
    v->slot = f->nslots++;
    return f->nvars++;
}

/* ------------------------------------------------------------------------ */
/* Generation                                                               */
/* ------------------------------------------------------------------------ */

typedef struct Scope {
    int vars[MAXV]; /* variables visible here (reads) */
    int nvars;
} Scope;

typedef struct LoopCtx {
    int loop_id;
    int label_id; /* 0: unlabelled */
} LoopCtx;

typedef struct Gen {
    Rng *r;
    Prog *p;
    Func *f;
    int budget;
    int nloops;
    LoopCtx loops[16];
    int nloopstack;
    int next_loop_id;
    int nw, nb, ni, nx;
    bool terminal_done;
} Gen;

static bool assignable(const Func *f, int v) {
    VarKind k = f->vars[v].kind;
    return k == VK_LOCAL || k == VK_G || k == VK_STATIC;
}

static int pick_var(Gen *g, const Scope *sc, bool for_write, bool i32_only) {
    int tries;
    for (tries = 0; tries < 50; tries++) {
        int v = sc->vars[below(g->r, sc->nvars)];
        if (for_write && !assignable(g->f, v)) continue;
        if (i32_only && g->f->vars[v].kind == VK_LOOPJ) continue;
        return v;
    }
    return 0; /* v0: always visible, assignable, i32 */
}

static Expr gen_cond(Gen *g, const Scope *sc) {
    Expr e;
    e.var = pick_var(g, sc, false, true);
    e.k = below(g->r, 6);
    e.m = 2 + below(g->r, 2);
    switch (below(g->r, 3)) {
    case 0:
        e.op = X_EQMOD;
        e.k %= e.m;
        break;
    case 1: e.op = X_GT; break;
    default: e.op = X_LT; break;
    }
    return e;
}

static Stmt *gen_simple(Gen *g, const Scope *sc, bool in_defer) {
    Stmt *s;
    int c = below(g->r, in_defer ? 6 : 5);
    switch (c) {
    case 0:
    case 5:
        s = new_stmt(g->p, S_PRINT);
        s->var = pick_var(g, sc, false, false);
        return s;
    case 1:
        s = new_stmt(g->p, S_SET);
        s->var = pick_var(g, sc, true, true);
        s->src = pick_var(g, sc, false, true);
        s->k = below(g->r, 50);
        return s;
    case 2:
        s = new_stmt(g->p, S_ADD);
        s->var = pick_var(g, sc, true, true);
        s->k = 1 + below(g->r, 9);
        return s;
    case 3:
        s = new_stmt(g->p, in_defer || pct(g->r, 50) ? S_NOTE : S_INC);
        s->var = s->kind == S_NOTE ? pick_var(g, sc, false, true) : pick_var(g, sc, true, true);
        return s;
    default:
        s = new_stmt(g->p, S_ASSERT);
        s->var = pick_var(g, sc, false, true);
        return s;
    }
}

static Block *gen_block(Gen *g, Scope *sc, int depth, int max_stmts);

static Stmt *gen_stmt(Gen *g, Scope *sc, int depth, Block *into) {
    Stmt *s;
    int c = below(g->r, 100);
    g->budget--;
    if (depth >= 4 || g->budget <= 0) c = below(g->r, 40); /* simple statements only, mostly */
    if (c < 14) return gen_simple(g, sc, false);
    if (c < 30) {
        s = new_stmt(g->p, S_DEFER);
        s->body = gen_simple(g, sc, true);
        return s;
    }
    if (c < 36) {
        s = new_stmt(g->p, S_LABEL);
        return s;
    }
    if (c < 40) {
        s = new_stmt(g->p, S_GOTO);
        s->target = 0; /* resolved later */
        return s;
    }
    if (c < 48) {
        s = new_stmt(g->p, S_IF);
        s->cond = gen_cond(g, sc);
        s->a = gen_block(g, sc, depth + 1, 4);
        if (pct(g->r, 40)) s->b = gen_block(g, sc, depth + 1, 3);
        return s;
    }
    if (c < 54 && g->nloopstack > 0) {
        /* break / continue to the innermost or a labelled enclosing loop,
         * usually under a condition */
        Stmt *j = new_stmt(g->p, pct(g->r, 50) ? S_BREAK : S_CONT);
        int pickl = g->nloopstack - 1;
        if (pct(g->r, 50)) {
            int k = below(g->r, g->nloopstack);
            if (g->loops[k].label_id) pickl = k;
        }
        j->target = g->loops[pickl].loop_id;
        j->label_id = g->loops[pickl].label_id;
        j->labelled = j->label_id != 0 && (pickl != g->nloopstack - 1 || pct(g->r, 50));
        if (pct(g->r, 80)) {
            s = new_stmt(g->p, S_IF);
            s->cond = gen_cond(g, sc);
            s->a = new_block(g->p);
            if (pct(g->r, 50)) block_add(g->p, s->a, gen_simple(g, sc, false));
            block_add(g->p, s->a, j);
            return s;
        }
        return j;
    }
    if (c < 60) {
        s = new_stmt(g->p, S_RETURN);
        s->var = pick_var(g, sc, false, true);
        s->k = below(g->r, 100);
        if (pct(g->r, 85)) {
            Stmt *w = new_stmt(g->p, S_IF);
            w->cond = gen_cond(g, sc);
            w->a = new_block(g->p);
            block_add(g->p, w->a, s);
            return w;
        }
        return s;
    }
    if (c < 64) {
        s = new_stmt(g->p, S_SWITCH);
        s->var = pick_var(g, sc, false, true);
        s->ncases = 1 + below(g->r, 3);
        s->cases = palloc(g->p, (size_t)s->ncases * sizeof *s->cases);
        s->masks = palloc(g->p, (size_t)s->ncases * sizeof *s->masks);
        {
            int used = 0, i;
            for (i = 0; i < s->ncases; i++) {
                int m = 0, v;
                for (v = 0; v < 3; v++)
                    if (!(used & (1 << v)) && pct(g->r, 45)) m |= 1 << v;
                if (!m) {
                    for (v = 0; v < 3; v++)
                        if (!(used & (1 << v))) {
                            m = 1 << v;
                            break;
                        }
                }
                if (!m) break;
                used |= m;
                s->masks[i] = m;
                s->cases[i] = gen_block(g, sc, depth + 1, 3);
            }
            s->ncases = i;
            if (pct(g->r, 50)) s->deflt = gen_block(g, sc, depth + 1, 3);
            if (s->ncases == 0 && !s->deflt) s->deflt = gen_block(g, sc, depth + 1, 2);
        }
        return s;
    }
    if (c < 70 && depth < 4 && !(g->f->terminal && g->budget < 3)) {
        s = new_stmt(g->p, S_STATIC);
        s->var = -1;
        return s;
    }
    if (c < 74 && g->f->terminal && !g->terminal_done && depth <= 2 && pct(g->r, 50)) {
        g->terminal_done = true;
        switch (below(g->r, 3)) {
        case 0:
            s = new_stmt(g->p, S_EXIT);
            s->k = 3 + below(g->r, 7);
            break;
        case 1: s = new_stmt(g->p, S_PANIC); break;
        default:
            s = new_stmt(g->p, S_TRY);
            s->var = pick_var(g, sc, false, true);
            s->k = below(g->r, 30);
            break;
        }
        if (s->kind != S_TRY && pct(g->r, 60)) {
            Stmt *w = new_stmt(g->p, S_IF);
            w->cond = gen_cond(g, sc);
            w->a = new_block(g->p);
            block_add(g->p, w->a, s);
            return w;
        }
        return s;
    }
    if (c < 100 && depth < 4 && g->nloopstack < 16) {
        /* a loop */
        int kind = below(g->r, 3);
        Stmt *lp;
        Scope inner = *sc;
        lp = new_stmt(g->p, kind == 0 ? S_WHILE : kind == 1 ? S_COUNT : S_FORIN);
        lp->loop_id = ++g->next_loop_id;
        lp->label_id = pct(g->r, 50) ? ++g->p->next_id : 0;
        lp->n = below(g->r, 4);
        if (kind == 0) {
            Stmt *rs = new_stmt(g->p, S_RESET);
            lp->wvar = add_var(g->f, VK_W, "w", g->nw++);
            if (lp->wvar < 0) return gen_simple(g, sc, false);
            rs->var = lp->wvar;
            block_add(g->p, into, rs); /* the reset statement right before the loop */
        } else if (kind == 1) {
            lp->ivar = add_var(g->f, VK_LOOPI, "i", g->ni++);
            if (lp->ivar < 0) return gen_simple(g, sc, false);
            inner.vars[inner.nvars++] = lp->ivar;
        } else {
            lp->arr = below(g->r, NARRS);
            lp->xvar = add_var(g->f, VK_LOOPX, "x", g->nx);
            if (lp->xvar < 0) return gen_simple(g, sc, false);
            inner.vars[inner.nvars++] = lp->xvar;
            lp->jvar = -1;
            if (pct(g->r, 50)) {
                lp->jvar = add_var(g->f, VK_LOOPJ, "j", g->nx);
                if (lp->jvar >= 0) inner.vars[inner.nvars++] = lp->jvar;
            }
            g->nx++;
        }
        g->loops[g->nloopstack].loop_id = lp->loop_id;
        g->loops[g->nloopstack].label_id = lp->label_id;
        g->nloopstack++;
        lp->a = gen_block(g, &inner, depth + 1, 5);
        g->nloopstack--;
        return lp;
    }
    return gen_simple(g, sc, false);
}

static Block *gen_block(Gen *g, Scope *sc, int depth, int max_stmts) {
    Block *b = new_block(g->p);
    Scope local = *sc;
    int n = 1 + below(g->r, max_stmts), i;
    if (depth > 0 && pct(g->r, 15) && g->p->nstatics < MAXSTATIC && local.nvars < MAXV) {
        /* a STAY HERE static inside a nested block (loop bodies included) */
        Stmt *st = new_stmt(g->p, S_STATIC);
        int v = add_var(g->f, VK_STATIC, "s", g->p->nstatics);
        if (v >= 0) {
            g->f->vars[v].slot = g->p->nstatics;
            g->p->static_init[g->p->nstatics++] = below(g->r, 100);
            st->var = v;
            block_add(g->p, b, st);
            local.vars[local.nvars++] = v;
        }
    }
    for (i = 0; i < n; i++) {
        Stmt *s = gen_stmt(g, &local, depth, b);
        if (s->kind == S_STATIC) {
            int v;
            if (g->p->nstatics >= MAXSTATIC || local.nvars >= MAXV) continue;
            v = add_var(g->f, VK_STATIC, "s", g->p->nstatics);
            if (v < 0) continue;
            g->f->vars[v].slot = g->p->nstatics;
            g->p->static_init[g->p->nstatics++] = below(g->r, 100);
            s->var = v;
            local.vars[local.nvars++] = v;
        }
        block_add(g->p, b, s);
    }
    return b;
}

/* ---- goto target resolution ---- */

typedef struct Anc {
    Block *b;
    int i;
} Anc;

typedef struct Cand {
    int label_id;
    bool backward;
} Cand;

static bool is_target_stmt(const Stmt *s, int *label) {
    if (s->kind == S_LABEL) {
        *label = s->id;
        return true;
    }
    if ((s->kind == S_WHILE || s->kind == S_COUNT || s->kind == S_FORIN) && s->label_id) {
        *label = s->label_id;
        return true;
    }
    return false;
}

static void resolve_block(Gen *g, Block *b, Anc *anc, int nanc);

static void resolve_stmt(Gen *g, Stmt *s, Anc *anc, int nanc) {
    int i;
    if (s->kind == S_GOTO) {
        Cand cands[256];
        int nc = 0, lv;
        for (lv = nanc - 1; lv >= 0 && nc < 256; lv--) {
            Block *b = anc[lv].b;
            int at = anc[lv].i, j;
            for (j = 0; j < b->n && nc < 256; j++) {
                int label;
                if (!is_target_stmt(b->s[j], &label)) continue;
                if (j > at) {
                    int d;
                    bool ok = true;
                    for (d = at + 1; d < j; d++)
                        if (b->s[d]->kind == S_DEFER) ok = false; /* E0514 */
                    if (!ok) continue;
                    cands[nc].backward = false;
                } else {
                    cands[nc].backward = true;
                }
                cands[nc].label_id = label;
                nc++;
            }
        }
        if (nc == 0) {
            s->kind = S_PRINT; /* nowhere to go: a print instead */
            s->var = 0;
            return;
        }
        {
            Cand c = cands[below(g->r, nc)];
            s->target = c.label_id;
            if (c.backward) {
                s->bvar = add_var(g->f, VK_B, "b", g->nb++);
                if (s->bvar < 0) {
                    s->kind = S_PRINT;
                    s->var = 0;
                }
            }
        }
        return;
    }
    if (s->a) resolve_block(g, s->a, anc, nanc);
    if (s->b) resolve_block(g, s->b, anc, nanc);
    for (i = 0; i < s->ncases; i++) resolve_block(g, s->cases[i], anc, nanc);
    if (s->deflt) resolve_block(g, s->deflt, anc, nanc);
}

static void resolve_block(Gen *g, Block *b, Anc *anc, int nanc) {
    int i;
    if (nanc >= 64) die("nesting too deep");
    anc[nanc].b = b;
    for (i = 0; i < b->n; i++) {
        anc[nanc].i = i;
        resolve_stmt(g, b->s[i], anc, nanc + 1);
    }
}

static void gen_func(Rng *r, Prog *p, Func *f, bool terminal) {
    Gen g;
    Scope sc;
    Anc anc[64];
    int i;
    memset(&g, 0, sizeof g);
    g.r = r;
    g.p = p;
    g.f = f;
    g.budget = 25 + below(r, 30);
    f->terminal = terminal;
    sc.nvars = 0;
    for (i = 0; i < NLOCALS; i++) sc.vars[sc.nvars++] = add_var(f, VK_LOCAL, "v", i);
    {
        int gv = add_var(f, VK_G, "g", 0);
        f->vars[gv].slot = -1;
        f->nslots--;
        snprintf(f->vars[gv].name, sizeof f->vars[gv].name, "g");
        sc.vars[sc.nvars++] = gv;
    }
    f->first_static = p->nstatics;
    {
        int ns = below(r, 3), k;
        for (k = 0; k < ns && p->nstatics < MAXSTATIC; k++) {
            int v = add_var(f, VK_STATIC, "s", p->nstatics);
            f->vars[v].slot = p->nstatics;
            p->static_init[p->nstatics++] = below(r, 100);
            sc.vars[sc.nvars++] = v;
        }
        f->nstatics = ns;
    }
    f->body = new_block(p);
    while (g.budget > 0) {
        Stmt *s = gen_stmt(&g, &sc, 0, f->body);
        if (s->kind == S_STATIC) {
            int v;
            if (p->nstatics >= MAXSTATIC || sc.nvars >= MAXV) continue;
            v = add_var(f, VK_STATIC, "s", p->nstatics);
            if (v < 0) continue;
            f->vars[v].slot = p->nstatics;
            p->static_init[p->nstatics++] = below(r, 100);
            s->var = v;
            sc.vars[sc.nvars++] = v;
        }
        block_add(p, f->body, s);
    }
    if (terminal && !g.terminal_done) {
        /* the terminal statement at a random top-level position (so it is
         * usually reached): an exit, a panic or a TRUST ME that may fail */
        Stmt *s;
        int at = below(r, f->body->n + 1), k;
        switch (below(r, 3)) {
        case 0:
            s = new_stmt(p, S_EXIT);
            s->k = 3 + below(r, 7);
            break;
        case 1: s = new_stmt(p, S_PANIC); break;
        default:
            s = new_stmt(p, S_TRY);
            s->var = below(r, NLOCALS);
            s->k = below(r, 40);
            break;
        }
        block_add(p, f->body, s); /* grow, then shift into place */
        for (k = f->body->n - 1; k > at; k--) f->body->s[k] = f->body->s[k - 1];
        f->body->s[at] = s;
    }
    {
        Stmt *ret = new_stmt(p, S_RETURN);
        ret->var = 0;
        ret->k = 0;
        block_add(p, f->body, ret);
    }
    resolve_block(&g, f->body, anc, 0);
    f->arg = below(r, 20);
}

static void generate(Prog *p, uint64_t seed, unsigned index, unsigned per_prog) {
    Rng r;
    int i;
    memset(p, 0, sizeof *p);
    r.s = seed * 0x100000001B3ull ^ (uint64_t)index * 0x9E3779B97F4A7C15ull ^ (uint64_t)per_prog;
    rng_next(&r);
    for (i = 0; i < NARRS; i++) {
        int k;
        p->arrlen[i] = 3 + i;
        for (k = 0; k < p->arrlen[i]; k++) p->arr[i][k] = below(&r, 10);
    }
    p->nfuncs = (int)per_prog;
    p->funcs = xcalloc((size_t)p->nfuncs, sizeof *p->funcs);
    {
        bool terminal = pct(&r, 45);
        for (i = 0; i < p->nfuncs; i++) {
            p->funcs[i].index = i;
            gen_func(&r, p, &p->funcs[i], terminal && i == p->nfuncs - 1);
        }
    }
    /* main: every function once in order, some twice (statics persist), the
     * terminal one last */
    for (i = 0; i < p->nfuncs && p->ncalls < 60; i++) {
        bool term = p->funcs[i].terminal;
        if (term) continue;
        p->calls[p->ncalls++] = i;
        if (pct(&r, 30)) p->calls[p->ncalls++] = i;
    }
    if (p->funcs[p->nfuncs - 1].terminal) p->calls[p->ncalls++] = p->nfuncs - 1;
}

/* ------------------------------------------------------------------------ */
/* Emission                                                                 */
/* ------------------------------------------------------------------------ */

typedef struct Emit {
    Buf *b;
    int line;
    const Func *f;
    const Prog *p;
} Emit;

static void eline(Emit *e, int depth, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    int i;
    for (i = 0; i < depth; i++) bputs(e->b, "    ");
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    bputs(e->b, tmp);
    bputs(e->b, "\n");
    e->line++;
}

static const char *vn(const Emit *e, int v) { return e->f->vars[v].name; }

static void expr_text(const Emit *e, const Expr *x, char *out, size_t cap) {
    switch (x->op) {
    case X_EQMOD: snprintf(out, cap, "%s %% %d == %d", vn(e, x->var), x->m, x->k); break;
    case X_GT: snprintf(out, cap, "%s > %d", vn(e, x->var), x->k); break;
    case X_LT: snprintf(out, cap, "%s < %d", vn(e, x->var), x->k); break;
    case X_GE: snprintf(out, cap, "%s >= %d", vn(e, x->var), x->k); break;
    default: snprintf(out, cap, "%s", vn(e, x->var)); break;
    }
}

static void emit_block(Emit *e, const Block *b, int depth);

/* the text of a simple statement (prints, assignments, notes, asserts) */
static void simple_text(const Emit *e, const Stmt *s, bool deferred, char *out, size_t cap) {
    switch (s->kind) {
    case S_PRINT:
        snprintf(out, cap, "TALK TO THE HAND \"%c%d \", %s", deferred ? 'd' : 'p', s->id, vn(e, s->var));
        break;
    case S_SET:
        snprintf(out, cap, "GET TO THE CHOPPER %s HERE IS MY INVITATION (%s + %d) %% 1000", vn(e, s->var), vn(e, s->src),
                 s->k);
        break;
    case S_ADD: snprintf(out, cap, "GET TO THE CHOPPER %s GET UP %d", vn(e, s->var), s->k); break;
    case S_INC: snprintf(out, cap, "IT'S TURBO TIME %s", vn(e, s->var)); break;
    case S_NOTE: snprintf(out, cap, "DO IT NOW note(%d, %s)", s->id, vn(e, s->var)); break;
    case S_ASSERT: snprintf(out, cap, "TRUST ME %s >= 0, \"t%d\"", vn(e, s->var), s->id); break;
    default: die("simple_text: kind %d", (int)s->kind);
    }
}

static void emit_stmt(Emit *e, Stmt *s, int depth) {
    char t[512], c[256];
    int i;
    switch (s->kind) {
    case S_PRINT:
    case S_SET:
    case S_ADD:
    case S_INC:
    case S_NOTE:
    case S_ASSERT:
        simple_text(e, s, false, t, sizeof t);
        eline(e, depth, "%s", t);
        break;
    case S_DEFER:
        simple_text(e, s->body, true, t, sizeof t);
        eline(e, depth, "REMEMBER WHEN I SAID I'D KILL YOU LAST %s", t);
        break;
    case S_IF:
        expr_text(e, &s->cond, c, sizeof c);
        eline(e, depth, "BECAUSE I'M GOING TO SAY PLEASE %s", c);
        emit_block(e, s->a, depth + 1);
        if (s->b) {
            eline(e, depth, "BULLSHIT");
            emit_block(e, s->b, depth + 1);
        }
        eline(e, depth, "YOU HAVE NO RESPECT FOR LOGIC");
        break;
    case S_RESET: eline(e, depth, "GET TO THE CHOPPER %s HERE IS MY INVITATION 0", vn(e, s->var)); break;
    case S_WHILE:
    case S_COUNT:
    case S_FORIN:
        if (s->label_id) eline(e, depth, "LET'S PARTY L%d", s->label_id);
        if (s->kind == S_WHILE)
            eline(e, depth, "STICK AROUND %s < %d ONE MORE REP %s GET UP 1", vn(e, s->wvar), s->n, vn(e, s->wvar));
        else if (s->kind == S_COUNT)
            eline(e, depth, "TWO WEEKS %s: i32 FROM 0 UNTIL %d", vn(e, s->ivar), s->n);
        else if (s->jvar >= 0)
            eline(e, depth, "TWO WEEKS %s, %s IN arr%d", vn(e, s->jvar), vn(e, s->xvar), s->arr);
        else
            eline(e, depth, "TWO WEEKS %s IN arr%d", vn(e, s->xvar), s->arr);
        emit_block(e, s->a, depth + 1);
        eline(e, depth, "CHILL");
        break;
    case S_SWITCH:
        eline(e, depth, "WHO IS YOUR DADDY AND WHAT DOES HE DO %s %% 3", vn(e, s->var));
        for (i = 0; i < s->ncases; i++) {
            char vals[32] = "";
            int v;
            for (v = 0; v < 3; v++)
                if (s->masks[i] & (1 << v)) snprintf(vals + strlen(vals), sizeof vals - strlen(vals), "%s%d", vals[0] ? ", " : "", v);
            eline(e, depth, "MY DADDY IS %s", vals);
            emit_block(e, s->cases[i], depth + 1);
        }
        if (s->deflt) {
            eline(e, depth, "YOU LACK DISCIPLINE");
            emit_block(e, s->deflt, depth + 1);
        }
        eline(e, depth, "STOP WHINING");
        break;
    case S_BREAK:
        if (s->labelled) eline(e, depth, "GET OUT L%d", s->label_id);
        else eline(e, depth, "GET OUT");
        break;
    case S_CONT:
        if (s->labelled) eline(e, depth, "DON'T DISTURB MY FRIEND HE'S DEAD TIRED L%d", s->label_id);
        else eline(e, depth, "DON'T DISTURB MY FRIEND HE'S DEAD TIRED");
        break;
    case S_GOTO:
        if (s->bvar >= 0) {
            eline(e, depth, "BECAUSE I'M GOING TO SAY PLEASE %s < 2", vn(e, s->bvar));
            eline(e, depth + 1, "IT'S TURBO TIME %s", vn(e, s->bvar));
            eline(e, depth + 1, "SEE YOU AT THE PARTY L%d", s->target);
            eline(e, depth, "YOU HAVE NO RESPECT FOR LOGIC");
        } else {
            eline(e, depth, "SEE YOU AT THE PARTY L%d", s->target);
        }
        break;
    case S_LABEL:
        eline(e, depth, "LET'S PARTY L%d", s->id);
        eline(e, depth, "TALK TO THE HAND \"L%d\"", s->id);
        break;
    case S_RETURN: eline(e, depth, "I'LL BE BACK %s + %d", vn(e, s->var), s->k); break;
    case S_STATIC:
        eline(e, depth, "STAY HERE HEY CHRISTMAS TREE %s: i32 YOU SET US UP %d", vn(e, s->var),
              e->p->static_init[e->f->vars[s->var].slot]);
        break;
    case S_EXIT: eline(e, depth, "I WON'T BE BACK %d", s->k); break;
    case S_PANIC:
        s->line = e->line;
        s->col = depth * 4 + 1;
        eline(e, depth, "WHAT THE FUCK DID I DO WRONG \"boom%d\"", s->id);
        break;
    case S_TRY:
        s->line = e->line;
        s->col = depth * 4 + 10;
        eline(e, depth, "TRUST ME %s < %d, \"a%d\"", vn(e, s->var), s->k, s->id);
        break;
    }
}

static void emit_block(Emit *e, const Block *b, int depth) {
    int i;
    for (i = 0; i < b->n; i++) emit_stmt(e, b->s[i], depth);
}

static void emit_program(Prog *p, Buf *out) {
    Emit e;
    int i, k;
    e.b = out;
    e.line = 1;
    e.f = NULL;
    e.p = p;
    eline(&e, 0, "// gen_defer program (tests/gen/gen_defer.c): defers, gotos, statics and early exits");
    eline(&e, 0, "HEY CHRISTMAS TREE g: i32 YOU SET US UP 0");
    for (i = 0; i < NARRS; i++) {
        char vals[64] = "";
        for (k = 0; k < p->arrlen[i]; k++)
            snprintf(vals + strlen(vals), sizeof vals - strlen(vals), "%s%d", k ? ", " : "", p->arr[i][k]);
        eline(&e, 0, "HEY CHRISTMAS TREE arr%d: [%d]i32 YOU SET US UP {%s}", i, p->arrlen[i], vals);
    }
    eline(&e, 0, "");
    eline(&e, 0, "LISTEN TO ME VERY CAREFULLY note(id: i32, v: i32)");
    eline(&e, 1, "TALK TO THE HAND \"n\", id, \" \", v");
    eline(&e, 1, "IT'S TURBO TIME g");
    eline(&e, 0, "HASTA LA VISTA, BABY");
    for (i = 0; i < p->nfuncs; i++) {
        Func *f = &p->funcs[i];
        int v;
        e.f = f;
        eline(&e, 0, "");
        eline(&e, 0, "LISTEN TO ME VERY CAREFULLY f%d(a: i32) GIVE THESE PEOPLE AIR i32", i);
        for (v = 0; v < f->nvars; v++) {
            const Var *x = &f->vars[v];
            if (x->kind == VK_LOCAL)
                eline(&e, 1, "HEY CHRISTMAS TREE %s: i32 YOU SET US UP %s", x->name, v == 0 ? "a" : (v == 1 ? "7" : v == 2 ? "20" : "1"));
            else if (x->kind == VK_W || x->kind == VK_B)
                eline(&e, 1, "HEY CHRISTMAS TREE %s: i32", x->name);
        }
        for (k = 0; k < f->nstatics; k++) {
            int sidx = f->first_static + k;
            eline(&e, 1, "STAY HERE HEY CHRISTMAS TREE s%d: i32 YOU SET US UP %d", sidx, p->static_init[sidx]);
        }
        emit_block(&e, f->body, 1);
        eline(&e, 0, "HASTA LA VISTA, BABY");
    }
    eline(&e, 0, "");
    eline(&e, 0, "IT'S SHOWTIME");
    eline(&e, 0, "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND \"main-defer g \", g");
    eline(&e, 0, "HEY CHRISTMAS TREE r: i32");
    for (i = 0; i < p->ncalls; i++) {
        int fi = p->calls[i];
        eline(&e, 0, "GET TO THE CHOPPER r HERE IS MY INVITATION f%d(%d)", fi, p->funcs[fi].arg + i);
        eline(&e, 0, "TALK TO THE HAND \"r%d \", r", i);
    }
    eline(&e, 0, "YOU HAVE BEEN TERMINATED");
}

/* ------------------------------------------------------------------------ */
/* The oracle: an interpreter of the model                                  */
/* ------------------------------------------------------------------------ */

typedef enum SigKind { SG_NORMAL, SG_BREAK, SG_CONT, SG_RET, SG_GOTO, SG_EXIT, SG_PANIC } SigKind;

typedef struct Signal {
    SigKind kind;
    int target;
    int64_t value;
    const Stmt *at; /* the panicking statement */
} Signal;

typedef struct Interp {
    const Prog *p;
    int64_t g;
    int64_t statics[MAXSTATIC];
    Buf *out;
    long steps;
} Interp;

typedef struct Frame {
    const Func *f;
    int64_t slot[MAXV];
} Frame;

static Signal normal(void) {
    Signal s;
    memset(&s, 0, sizeof s);
    s.kind = SG_NORMAL;
    return s;
}

static int64_t *loc(Interp *in, Frame *fr, int v) {
    const Var *x = &fr->f->vars[v];
    if (x->kind == VK_G) return &in->g;
    if (x->kind == VK_STATIC) return &in->statics[x->slot];
    return &fr->slot[x->slot];
}

static bool eval_cond(Interp *in, Frame *fr, const Expr *e) {
    int64_t v = *loc(in, fr, e->var);
    switch (e->op) {
    case X_EQMOD: return v % e->m == e->k;
    case X_GT: return v > e->k;
    case X_LT: return v < e->k;
    case X_GE: return v >= e->k;
    default: return v != 0;
    }
}

static Signal exec_block(Interp *in, Frame *fr, const Block *b);

/* a simple statement (also run as a deferred statement) */
static Signal exec_simple(Interp *in, Frame *fr, const Stmt *s, bool deferred) {
    switch (s->kind) {
    case S_PRINT:
        bprintf(in->out, "%c%d %" PRId64 "\n", deferred ? 'd' : 'p', s->id, *loc(in, fr, s->var));
        break;
    case S_SET: *loc(in, fr, s->var) = (*loc(in, fr, s->src) + s->k) % 1000; break;
    case S_ADD: *loc(in, fr, s->var) += s->k; break;
    case S_INC: *loc(in, fr, s->var) += 1; break;
    case S_NOTE:
        bprintf(in->out, "n%d %" PRId64 "\n", s->id, *loc(in, fr, s->var));
        in->g += 1;
        break;
    case S_ASSERT:
        if (*loc(in, fr, s->var) < 0) die("model: a passing TRUST ME saw a negative value");
        break;
    default: die("exec_simple: kind %d", (int)s->kind);
    }
    return normal();
}

static int find_target(const Block *b, int label) {
    int j;
    for (j = 0; j < b->n; j++) {
        int l;
        if (is_target_stmt(b->s[j], &l) && l == label) return j;
    }
    return -1;
}

static Signal exec_loop_body(Interp *in, Frame *fr, const Stmt *s, bool *stop) {
    Signal sg = exec_block(in, fr, s->a);
    *stop = false;
    if (sg.kind == SG_BREAK && sg.target == s->loop_id) {
        *stop = true;
        return normal();
    }
    if (sg.kind == SG_CONT && sg.target == s->loop_id) return normal();
    if (sg.kind != SG_NORMAL) *stop = true;
    return sg;
}

static Signal exec_stmt(Interp *in, Frame *fr, const Stmt *s) {
    Signal sg;
    int i;
    if (++in->steps > 5000000) die("model: a generated program does not terminate (generator bug)");
    switch (s->kind) {
    case S_PRINT:
    case S_SET:
    case S_ADD:
    case S_INC:
    case S_NOTE:
    case S_ASSERT: return exec_simple(in, fr, s, false);
    case S_DEFER: die("exec_stmt: defer");
        break;
    case S_IF:
        if (eval_cond(in, fr, &s->cond)) return exec_block(in, fr, s->a);
        if (s->b) return exec_block(in, fr, s->b);
        return normal();
    case S_RESET: *loc(in, fr, s->var) = 0; return normal();
    case S_WHILE: {
        int64_t *w = loc(in, fr, s->wvar);
        while (*w < s->n) {
            bool stop;
            sg = exec_loop_body(in, fr, s, &stop);
            if (stop) return sg;
            *w += 1;
        }
        return normal();
    }
    case S_COUNT:
        for (i = 0; i < s->n; i++) {
            bool stop;
            *loc(in, fr, s->ivar) = i;
            sg = exec_loop_body(in, fr, s, &stop);
            if (stop) return sg;
        }
        return normal();
    case S_FORIN:
        for (i = 0; i < in->p->arrlen[s->arr]; i++) {
            bool stop;
            *loc(in, fr, s->xvar) = in->p->arr[s->arr][i];
            if (s->jvar >= 0) *loc(in, fr, s->jvar) = i;
            sg = exec_loop_body(in, fr, s, &stop);
            if (stop) return sg;
        }
        return normal();
    case S_SWITCH: {
        int64_t v = *loc(in, fr, s->var) % 3;
        for (i = 0; i < s->ncases; i++)
            if (s->masks[i] & (1 << v)) return exec_block(in, fr, s->cases[i]);
        if (s->deflt) return exec_block(in, fr, s->deflt);
        return normal();
    }
    case S_BREAK:
    case S_CONT:
        sg = normal();
        sg.kind = s->kind == S_BREAK ? SG_BREAK : SG_CONT;
        sg.target = s->target;
        return sg;
    case S_GOTO:
        if (s->bvar >= 0) {
            int64_t *b = loc(in, fr, s->bvar);
            if (*b >= 2) return normal();
            *b += 1;
        }
        sg = normal();
        sg.kind = SG_GOTO;
        sg.target = s->target;
        return sg;
    case S_LABEL: bprintf(in->out, "L%d\n", s->id); return normal();
    case S_RETURN:
        sg = normal();
        sg.kind = SG_RET;
        sg.value = *loc(in, fr, s->var) + s->k;
        return sg;
    case S_STATIC: return normal();
    case S_EXIT:
        sg = normal();
        sg.kind = SG_EXIT;
        sg.value = s->k;
        return sg;
    case S_PANIC:
        sg = normal();
        sg.kind = SG_PANIC;
        sg.at = s;
        return sg;
    case S_TRY:
        if (*loc(in, fr, s->var) < s->k) return normal();
        sg = normal();
        sg.kind = SG_PANIC;
        sg.at = s;
        return sg;
    }
    return normal();
}

typedef struct Pending {
    const Stmt *body;
    int pos;
} Pending;

/* run (and drop) the pending defers registered at position >= from, last
 * first; an exit or panic inside one stops everything */
static Signal run_defers(Interp *in, Frame *fr, Pending *pd, int *npd, int from) {
    while (*npd > 0 && pd[*npd - 1].pos >= from) {
        Signal sg = exec_simple(in, fr, pd[*npd - 1].body, true);
        (*npd)--;
        if (sg.kind == SG_EXIT || sg.kind == SG_PANIC) return sg;
    }
    return normal();
}

static Signal exec_block(Interp *in, Frame *fr, const Block *b) {
    Pending *pd = xmalloc((size_t)(b->n + 1) * sizeof *pd);
    int npd = 0, pc = 0;
    Signal sg, d;
    while (pc < b->n) {
        const Stmt *s = b->s[pc];
        if (s->kind == S_DEFER) {
            pd[npd].body = s->body;
            pd[npd].pos = pc;
            npd++;
            pc++;
            continue;
        }
        sg = exec_stmt(in, fr, s);
        if (sg.kind == SG_NORMAL) {
            pc++;
            continue;
        }
        if (sg.kind == SG_EXIT || sg.kind == SG_PANIC) {
            free(pd);
            return sg;
        }
        if (sg.kind == SG_GOTO) {
            int j = find_target(b, sg.target);
            if (j >= 0) {
                if (j <= pc) {
                    d = run_defers(in, fr, pd, &npd, j);
                    if (d.kind != SG_NORMAL) {
                        free(pd);
                        return d;
                    }
                }
                pc = j;
                continue;
            }
        }
        d = run_defers(in, fr, pd, &npd, 0);
        free(pd);
        return d.kind != SG_NORMAL ? d : sg;
    }
    d = run_defers(in, fr, pd, &npd, 0);
    free(pd);
    return d;
}

typedef struct Expect {
    Buf out;
    int status;
    Buf err; /* one required substring per line */
} Expect;

static void interpret(const Prog *p, Expect *ex) {
    Interp in;
    int i;
    memset(&in, 0, sizeof in);
    in.p = p;
    in.out = &ex->out;
    for (i = 0; i < p->nstatics; i++) in.statics[i] = p->static_init[i];
    ex->status = 0;
    for (i = 0; i < p->ncalls; i++) {
        const Func *f = &p->funcs[p->calls[i]];
        Frame fr;
        Signal sg;
        int v;
        memset(&fr, 0, sizeof fr);
        fr.f = f;
        for (v = 0; v < f->nvars; v++) {
            if (f->vars[v].kind != VK_LOCAL) continue;
            fr.slot[f->vars[v].slot] = v == 0 ? f->arg + i : v == 1 ? 7 : v == 2 ? 20 : 1;
        }
        sg = exec_block(&in, &fr, f->body);
        if (sg.kind == SG_EXIT) {
            ex->status = (int)sg.value;
            return;
        }
        if (sg.kind == SG_PANIC) {
            const Stmt *s = sg.at;
            ex->status = 1;
            if (s->kind == S_PANIC)
                bprintf(&ex->err, "WHAT THE FUCK DID I DO WRONG: boom%d (\n", s->id);
            else
                bprintf(&ex->err, "WHAT THE FUCK DID I DO WRONG: assertion failed: %s < %d: a%d (\n",
                        f->vars[s->var].name, s->k, s->id);
            bprintf(&ex->err, "prog.arnoldc:%d:%d)\n", s->line, s->col);
            return;
        }
        if (sg.kind != SG_RET) die("model: function f%d ended without returning (kind %d)", f->index, (int)sg.kind);
        bprintf(&ex->out, "r%d %" PRId64 "\n", i, sg.value);
    }
    bprintf(&ex->out, "main-defer g %" PRId64 "\n", in.g);
}

/* ------------------------------------------------------------------------ */
/* Harness                                                                  */
/* ------------------------------------------------------------------------ */

typedef struct Mode {
    const char *name;
    const char *flags[3];
} Mode;

typedef struct Harness {
    uint64_t seed;
    unsigned per_prog, start, nprogs, jobs, max_show;
    const char *out_dir, *arnoldc, *redecl;
    char **cc;
    size_t ncc;
    Mode modes[4];
    unsigned nmodes;
    bool strict_c, quiet;
    int timeout;
} Harness;

typedef struct Proc {
    bool ok;
    int status;
    bool timed_out;
    int sig;
} Proc;

static void sleep_ms(long ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static Proc run_proc(char *const argv[], const char *out_path, const char *err_path, int timeout_s) {
    Proc p;
    pid_t pid;
    int st = 0;
    long waited = 0, step = 1;
    memset(&p, 0, sizeof p);
    fflush(NULL);
    pid = fork();
    if (pid < 0) return p;
    if (pid == 0) {
        int in = open("/dev/null", O_RDONLY);
        int out = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        int err = open(err_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (in < 0 || out < 0 || err < 0) _exit(126);
        dup2(in, 0);
        dup2(out, 1);
        dup2(err, 2);
        close(in);
        close(out);
        close(err);
        execvp(argv[0], argv);
        fprintf(stderr, "gen_defer: cannot execute %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    for (;;) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) break;
        if (r < 0 && errno != EINTR) return p;
        if (waited >= (long)timeout_s * 1000) {
            kill(pid, SIGKILL);
            waitpid(pid, &st, 0);
            p.timed_out = true;
            return p;
        }
        sleep_ms(step);
        waited += step;
        if (step < 20) step *= 2;
    }
    if (WIFEXITED(st)) {
        p.ok = true;
        p.status = WEXITSTATUS(st);
    } else if (WIFSIGNALED(st)) {
        p.sig = WTERMSIG(st);
    }
    return p;
}

typedef struct Argv {
    char **v;
    size_t n, cap;
} Argv;

static void arg(Argv *a, const char *s) {
    if (a->n + 1 >= a->cap) {
        a->cap = a->cap ? a->cap * 2 : 32;
        a->v = xrealloc(a->v, a->cap * sizeof *a->v);
    }
    a->v[a->n++] = (char *)s;
    a->v[a->n] = NULL;
}

static void add_head(Buf *rep, const char *title, const Buf *text, unsigned max_lines) {
    size_t i = 0;
    unsigned lines = 0;
    bprintf(rep, "  %s:\n", title);
    while (text->d && i < text->n && lines < max_lines) {
        size_t e = i;
        while (e < text->n && text->d[e] != '\n') e++;
        bputs(rep, "    | ");
        bput(rep, text->d + i, e - i);
        bputs(rep, "\n");
        i = e + 1;
        lines++;
    }
}

static void first_diff(Buf *rep, const Buf *want, const Buf *got) {
    size_t i = 0, line = 1, ls = 0;
    while (i < want->n && i < got->n && want->d[i] == got->d[i]) {
        if (want->d[i] == '\n') {
            line++;
            ls = i + 1;
        }
        i++;
    }
    bprintf(rep, "  stdout differs at line %zu:\n", line);
    {
        Buf w = {0}, g = {0};
        if (ls < want->n) bput(&w, want->d + ls, want->n - ls);
        if (ls < got->n) bput(&g, got->d + ls, got->n - ls);
        add_head(rep, "expected (from there)", &w, 6);
        add_head(rep, "actual (from there)", &g, 6);
        bfree(&w);
        bfree(&g);
    }
}

enum { R_PASS = 0, R_FAIL = 1 };

static bool err_has(const Buf *err, const Buf *needles) {
    const char *p = needles->d ? needles->d : "";
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char *needle = xmalloc(len + 1);
        bool ok;
        memcpy(needle, p, len);
        needle[len] = '\0';
        ok = err->d && strstr(err->d, needle) != NULL;
        free(needle);
        if (!ok) return false;
        p += len + (nl ? 1 : 0);
    }
    return true;
}

static int run_one(const Harness *h, unsigned index) {
    Prog p;
    Expect ex;
    Buf src = {0}, rep = {0}, tmp = {0};
    char *dir = pathf("%s/p%06u", h->out_dir, index);
    char *src_path = pathf("%s/prog.arnoldc", dir), *res = pathf("%s/result", dir);
    Argv a = {0};
    bool ok = true;
    unsigned m;

    memset(&ex, 0, sizeof ex);
    generate(&p, h->seed, index, h->per_prog);
    emit_program(&p, &src);
    interpret(&p, &ex);
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) die("cannot create %s: %s", dir, strerror(errno));
    if (!write_file(src_path, &src)) die("cannot write %s", src_path);
    bprintf(&tmp, "%d\n", ex.status);
    write_file(pathf("%s/expected.exit", dir), &tmp);
    write_file(pathf("%s/expected.out", dir), &ex.out);
    write_file(pathf("%s/expected.err", dir), &ex.err);

    for (m = 0; h->arnoldc && ok && m < h->nmodes; m++) {
        const Mode *md = &h->modes[m];
        char *exe = pathf("%s/prog_%s", dir, md->name), *o = pathf("%s/%s.cc.out", dir, md->name);
        char *e = pathf("%s/%s.cc.err", dir, md->name), *ro = pathf("%s/%s.run.out", dir, md->name);
        char *re = pathf("%s/%s.run.err", dir, md->name);
        Buf cerr = {0}, out = {0}, err = {0};
        Proc pr;
        size_t k;
        a.n = 0;
        arg(&a, h->arnoldc);
        arg(&a, "prog.arnoldc");
        arg(&a, "-o");
        arg(&a, exe);
        for (k = 0; k < 3 && md->flags[k]; k++) arg(&a, md->flags[k]);
        if (m == 0 && h->strict_c) arg(&a, "--keep-c");
        {
            /* compile from the program's directory, so the panic position
             * names "prog.arnoldc" */
            char *cwd = getcwd(NULL, 0);
            if (chdir(dir) != 0) die("chdir %s: %s", dir, strerror(errno));
            pr = run_proc(a.v, o, e, h->timeout);
            if (cwd && chdir(cwd) != 0) die("chdir back: %s", strerror(errno));
            free(cwd);
        }
        read_file(e, &cerr);
        if (!pr.ok || pr.status != 0 || (cerr.d && (strstr(cerr.d, "E0699") || strstr(cerr.d, "error[")))) {
            bprintf(&rep, "[%s] arnoldc failed (%s):\n", md->name,
                    pr.timed_out ? "timeout" : pr.sig ? "killed by a signal" : "non-zero exit or an error");
            add_head(&rep, "stderr", &cerr, 30);
            ok = false;
        }
        if (ok && m == 0 && h->strict_c) {
            Buf serr = {0};
            char *kept = pathf("%s.c", exe), *so = pathf("%s/strict.out", dir), *se = pathf("%s/strict.err", dir);
            a.n = 0;
            for (k = 0; k < h->ncc; k++) arg(&a, h->cc[k]);
            arg(&a, "-std=c11");
            arg(&a, "-Wall");
            arg(&a, "-Wextra");
            arg(&a, "-Wpedantic");
            arg(&a, "-Werror");
            if (h->redecl) arg(&a, h->redecl);
            arg(&a, "-O2");
            arg(&a, "-fwrapv");
            arg(&a, "-fno-strict-aliasing");
            arg(&a, "-c");
            arg(&a, kept);
            arg(&a, "-o");
            arg(&a, pathf("%s/strict.o", dir));
            pr = run_proc(a.v, so, se, h->timeout);
            if (!pr.ok || pr.status != 0) {
                read_file(se, &serr);
                bputs(&rep, "strict-c failed (the generated C is not -Werror clean):\n");
                add_head(&rep, "stderr", &serr, 30);
                ok = false;
            }
            bfree(&serr);
            free(kept);
            free(so);
            free(se);
        }
        if (ok) {
            a.n = 0;
            arg(&a, exe);
            pr = run_proc(a.v, ro, re, h->timeout);
            read_file(ro, &out);
            read_file(re, &err);
            if (!pr.ok) {
                bprintf(&rep, "[%s] the program %s\n", md->name, pr.timed_out ? "timed out" : "was killed by a signal");
                add_head(&rep, "stderr", &err, 10);
                ok = false;
            } else if (pr.status != ex.status) {
                bprintf(&rep, "[%s] exit status %d, expected %d\n", md->name, pr.status, ex.status);
                add_head(&rep, "stderr", &err, 10);
                first_diff(&rep, &ex.out, &out);
                ok = false;
            } else if (out.n != ex.out.n || (out.n && memcmp(out.d, ex.out.d, out.n) != 0)) {
                bprintf(&rep, "[%s] ", md->name);
                first_diff(&rep, &ex.out, &out);
                ok = false;
            } else if (ex.err.n ? !err_has(&err, &ex.err) : (err.n != 0)) {
                bprintf(&rep, "[%s] stderr does not match:\n", md->name);
                add_head(&rep, "expected lines", &ex.err, 4);
                add_head(&rep, "actual", &err, 10);
                ok = false;
            } else if (err.d && (strstr(err.d, "runtime error:") || strstr(err.d, "Sanitizer"))) {
                bprintf(&rep, "[%s] sanitizer report:\n", md->name);
                add_head(&rep, "stderr", &err, 20);
                ok = false;
            }
        }
        bfree(&cerr);
        bfree(&out);
        bfree(&err);
        free(exe);
        free(o);
        free(e);
        free(ro);
        free(re);
    }
    {
        Buf rb = {0};
        bprintf(&rb, "%s %d\n%s", ok ? "PASS" : "FAIL", p.nfuncs, rep.d ? rep.d : "");
        write_file(res, &rb);
        bfree(&rb);
    }
    free_prog(&p);
    bfree(&src);
    bfree(&rep);
    bfree(&tmp);
    bfree(&ex.out);
    bfree(&ex.err);
    free(a.v);
    free(dir);
    free(src_path);
    free(res);
    return ok ? R_PASS : R_FAIL;
}

static const char *redecl_flag(char *const cc[], size_t ncc, const char *dir) {
    Argv a = {0};
    size_t i;
    Buf out = {0};
    char *o = pathf("%s/cc-version.out", dir), *e = pathf("%s/cc-version.err", dir);
    const char *flag = NULL;
    Proc pr;
    for (i = 0; i < ncc; i++) arg(&a, cc[i]);
    arg(&a, "--version");
    pr = run_proc(a.v, o, e, 30);
    if (pr.ok && read_file(o, &out)) {
        if (strstr(out.d, "clang")) flag = "-Wno-incompatible-library-redeclaration";
        else if (strstr(out.d, "gcc") || strstr(out.d, "GCC") || strstr(out.d, "Free Software"))
            flag = "-Wno-builtin-declaration-mismatch";
    }
    bfree(&out);
    free(a.v);
    free(o);
    free(e);
    return flag;
}

static void usage(FILE *f) {
    fputs("usage: gen_defer --seed S --count N --out DIR [--per-prog K] [--start I]\n"
          "                 [--arnoldc PATH] [--cc CC] [--strict-c] [--jobs J]\n"
          "                 [--timeout SECS] [--max-show M] [--modes O0,O2,O1] [--quiet]\n"
          "  N random functions, K per program (default 10); see the header of\n"
          "  tests/gen/gen_defer.c. Without --arnoldc the programs and their expected\n"
          "  outputs are only written.\n",
          f);
}

static bool add_mode(Harness *h, const char *name) {
    Mode *m;
    if (h->nmodes >= 4) return false;
    m = &h->modes[h->nmodes];
    memset(m, 0, sizeof *m);
    if (!strcmp(name, "O0")) {
        m->name = "O0";
        m->flags[0] = "-O0";
        m->flags[1] = "--checked";
    } else if (!strcmp(name, "O2")) {
        m->name = "O2";
        m->flags[0] = "-O2";
        m->flags[1] = "--unchecked";
    } else if (!strcmp(name, "O1")) {
        m->name = "O1";
        m->flags[0] = "-O1";
    } else {
        return false;
    }
    h->nmodes++;
    return true;
}

int main(int argc, char **argv) {
    Harness h;
    unsigned long count = 200;
    const char *cc = "cc", *modes = "O0,O2";
    unsigned *status;
    pid_t *pids;
    unsigned next, running = 0, done = 0, npass = 0, nfail = 0, shown = 0;
    unsigned long nfuncs = 0;
    time_t t0 = time(NULL);
    int i;
    memset(&h, 0, sizeof h);
    h.seed = 1;
    h.per_prog = 10;
    h.jobs = 8;
    h.timeout = 60;
    h.max_show = 5;
    for (i = 1; i < argc; i++) {
        const char *s = argv[i];
#define NEEDV()                                        \
    do {                                               \
        if (i + 1 >= argc) die("%s needs a value", s); \
    } while (0)
        if (!strcmp(s, "--seed")) { NEEDV(); h.seed = strtoull(argv[++i], NULL, 10); }
        else if (!strcmp(s, "--count")) { NEEDV(); count = strtoul(argv[++i], NULL, 10); }
        else if (!strcmp(s, "--per-prog")) { NEEDV(); h.per_prog = (unsigned)strtoul(argv[++i], NULL, 10); }
        else if (!strcmp(s, "--start")) { NEEDV(); h.start = (unsigned)strtoul(argv[++i], NULL, 10); }
        else if (!strcmp(s, "--out")) { NEEDV(); h.out_dir = argv[++i]; }
        else if (!strcmp(s, "--arnoldc")) { NEEDV(); h.arnoldc = argv[++i]; if (!*h.arnoldc) h.arnoldc = NULL; }
        else if (!strcmp(s, "--cc")) { NEEDV(); cc = argv[++i]; }
        else if (!strcmp(s, "--jobs")) { NEEDV(); h.jobs = (unsigned)strtoul(argv[++i], NULL, 10); }
        else if (!strcmp(s, "--timeout")) { NEEDV(); h.timeout = (int)strtol(argv[++i], NULL, 10); }
        else if (!strcmp(s, "--max-show")) { NEEDV(); h.max_show = (unsigned)strtoul(argv[++i], NULL, 10); }
        else if (!strcmp(s, "--modes")) { NEEDV(); modes = argv[++i]; }
        else if (!strcmp(s, "--strict-c")) h.strict_c = true;
        else if (!strcmp(s, "--quiet")) h.quiet = true;
        else if (!strcmp(s, "--help") || !strcmp(s, "-h")) { usage(stdout); return 0; }
        else { usage(stderr); die("unknown argument `%s`", s); }
#undef NEEDV
    }
    if (!h.out_dir) {
        usage(stderr);
        return 2;
    }
    {
        char *ms = xstrdup(modes), *tok = strtok(ms, ",");
        while (tok) {
            if (!add_mode(&h, tok)) die("unknown or too many modes in `%s` (O0, O2, O1)", modes);
            tok = strtok(NULL, ",");
        }
        free(ms);
        if (!h.nmodes) die("--modes is empty");
    }
    if (h.per_prog == 0 || h.per_prog > 50 || h.jobs == 0 || h.timeout <= 0)
        die("--per-prog (1..50), --jobs and --timeout must be positive");
    if (count < h.per_prog) h.per_prog = (unsigned)(count ? count : 1);
    h.nprogs = (unsigned)((count + h.per_prog - 1) / h.per_prog);
    if (h.nprogs == 0) h.nprogs = 1;
    {
        char *s = xstrdup(cc), *tok = strtok(s, " \t");
        while (tok) {
            h.cc = xrealloc(h.cc, (h.ncc + 1) * sizeof *h.cc);
            h.cc[h.ncc++] = tok;
            tok = strtok(NULL, " \t");
        }
        if (!h.ncc) die("empty --cc");
    }
    if (mkdir(h.out_dir, 0755) != 0 && errno != EEXIST) die("cannot create %s: %s", h.out_dir, strerror(errno));
    if (h.arnoldc && h.arnoldc[0] != '/') die("--arnoldc must be an absolute path (programs compile in their own directory)");
    if (h.out_dir[0] != '/') {
        char *cwd = getcwd(NULL, 0);
        if (!cwd) die("getcwd: %s", strerror(errno));
        h.out_dir = pathf("%s/%s", cwd, h.out_dir);
        free(cwd);
    }
    if (h.strict_c) h.redecl = redecl_flag(h.cc, h.ncc, h.out_dir);
    status = xcalloc(h.nprogs, sizeof *status);
    pids = xcalloc(h.nprogs, sizeof *pids);
    if (!h.quiet)
        printf("gen-defer: %u programs x %u functions (seed %" PRIu64 ", %u jobs, modes %s)%s\n", h.nprogs, h.per_prog,
               h.seed, h.jobs, modes, h.arnoldc ? "" : " - writing the programs only (no --arnoldc)");
    fflush(stdout);
    for (next = 0; done < h.nprogs;) {
        while (next < h.nprogs && running < h.jobs) {
            pid_t pid = fork();
            if (pid < 0) die("fork: %s", strerror(errno));
            if (pid == 0) _exit(run_one(&h, h.start + next));
            pids[next++] = pid;
            running++;
        }
        {
            int st;
            pid_t pid = waitpid(-1, &st, 0);
            unsigned k;
            if (pid < 0) {
                if (errno == EINTR) continue;
                die("waitpid: %s", strerror(errno));
            }
            for (k = 0; k < next; k++) {
                if (pids[k] == pid) {
                    status[k] = WIFEXITED(st) ? (unsigned)WEXITSTATUS(st) : 99u;
                    pids[k] = 0;
                    running--;
                    done++;
                    break;
                }
            }
        }
    }
    for (next = 0; next < h.nprogs; next++) {
        Buf r = {0};
        char *res = pathf("%s/p%06u/result", h.out_dir, h.start + next);
        if (read_file(res, &r) && r.n) {
            const char *sp = strchr(r.d, ' ');
            if (sp) nfuncs += strtoul(sp + 1, NULL, 10);
        }
        if (status[next] == R_PASS) {
            npass++;
        } else {
            nfail++;
            if (shown < h.max_show) {
                const char *nl = r.d ? strchr(r.d, '\n') : NULL;
                printf("---- %s p%06u (%s/p%06u; rerun: --start %u --count %u)\n%s",
                       status[next] == 99u ? "CRASH (worker)" : status[next] == 2 ? "GENERATOR ERROR" : "FAIL",
                       h.start + next, h.out_dir, h.start + next, h.start + next, h.per_prog,
                       nl ? nl + 1 : "(no report)\n");
                shown++;
            }
        }
        bfree(&r);
        free(res);
    }
    printf("gen-defer: %s: %lu functions in %u programs (seed %" PRIu64 ", modes %s): %u passed, %u failed, %ld s\n",
           nfail ? "FAIL" : "PASS", nfuncs, h.nprogs, h.seed, modes, npass, nfail, (long)(time(NULL) - t0));
    if (!h.arnoldc) printf("gen-defer: no --arnoldc given: the programs were written, nothing was checked\n");
    free(status);
    free(pids);
    free(h.cc[0]);
    free(h.cc);
    return nfail ? 1 : 0;
}
