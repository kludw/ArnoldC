/* gen_legacy.c - self-checking generator of random legacy ArnoldC programs
 * (REWRITE_PLAN §8 M1, §9 item 6).
 *
 * Usage:
 *   gen_legacy --seed N --count K --out DIR [--start I] [--t1] [--ext]
 *              [--multi-read] [--prefix P] [--quiet]
 *
 * Writes DIR/<P><index>.arnoldc for index = I .. I+K-1 (P defaults to "p",
 * the index is 6 digits) together with the sidecars tests/runner.c reads:
 *   .out   expected stdout bytes (always written, possibly empty)
 *   .in    stdin bytes (only when the program reads)
 *   .exit  expected exit status (only when it is not 0: a division by zero
 *          or a failed read panics with status 1 after the output so far)
 * and DIR/MANIFEST.tsv, one line per program, describing what it exercises
 * (tools/freeze_jar_goldens.sh uses it to sort programs into the §1.1
 * exclusion classes).
 *
 * Every program is built as an AST, printed as ArnoldC source, and executed
 * by the reference interpreter below to get its expected output. The
 * interpreter encodes our reading of the 1.x JVM semantics (legacy-jvm/src/
 * main/scala/org/arnoldc/ast/): 32-bit wrapping + - *, IDIV/IREM truncation
 * with ArithmeticException (exit 1) on a zero divisor, INT_MIN / -1 ==
 * INT_MIN and INT_MIN % -1 == 0, comparisons and KNOCK KNOCK / CONSIDER
 * THAT A DIVORCE yielding 0/1 (operands are pure atoms, so short-circuiting
 * is unobservable), int truthiness of if/while conditions, println(int) /
 * println(String), and ICONST_1/IRETURN when a non-void method falls off
 * its end. Program index i depends only on (seed, i, flags): rerun with
 * --start i --count 1 to reproduce a single program.
 *
 * DIALECTS
 *   default        literals stay inside [-32768, 32767], so the program means
 *                  the same in the default dialect, under --std=t1 and on the
 *                  1.x jar.
 *   --t1           compile with --std=t1: literals range over all of i32
 *                  (except -2147483648, which crashed 1.x) and the expected
 *                  output models SIPUSH truncation, (int16_t)(v & 0xFFFF).
 *   --ext          default dialect only (not accepted by the jar or t1): adds
 *                  full-range literals including -2147483648 (W0005 is just a
 *                  warning), DO IT NOW f(a, b), HEY CHRISTMAS TREE x without
 *                  YOU SET US UP, read-int without GET YOUR ASS TO MARS, reads
 *                  anywhere (several per program), `+` signs and odd spacing
 *                  in the input, and input without a final newline.
 *   --multi-read   allow several reads per program (implied by --ext). The
 *                  1.x jar loses buffered input between reads (§1.1), so such
 *                  programs are excluded from the jar differential.
 *
 * JAR SAFETY. Without --ext every program is also a valid 1.x program that
 * the jar compiles into a class the JVM verifier accepts. 1.x writes its
 * stack-map frames by hand (ClassWriter(0), V1_7), listing every variable
 * declared so far as an int at each label, so the generator:
 *   - declares every local in a prologue at the top of its function (a
 *     variable declared in a block and live at a later label fails
 *     verification, the §1.1 use-after-block row);
 *   - never places STICK AROUND directly after a label (after an if or a
 *     while, or first in an else branch): ASM 3.3.1 throws on a second
 *     F_FULL frame at the same offset; a filler statement goes between;
 *   - never puts I'LL BE BACK in main: 1.x rejected it at compile time
 *     (ReturnNode resolved main's "current method" as the class name:
 *     METHOD: <class> NOT DECLARED!), and --std=t1 reports E0109;
 *   - only puts I'LL BE BACK last in a block, and inside a branch only once
 *     a frame was emitted after the prologue (the F_SAME frame after a
 *     return would otherwise describe the method's initial locals);
 *   - never names a method main or after a java.lang.Object method, and
 *     keeps under 100 locals (1.x's visitMaxs(100, 100));
 *   - starts the file with IT'S SHOWTIME or LISTEN TO ME VERY CAREFULLY at
 *     column 1, never leaves trailing blanks on the last line, and never
 *     reads more than once unless --multi-read.
 * Termination: loops count a reserved counter from a literal bound of at
 * most 4; methods only call methods later in a fixed order, or themselves
 * through a guard `d LET OFF SOME STEAM BENNET 0` on a reserved depth
 * parameter that callers set to a literal in [0, 3]. Programs whose
 * interpretation still exceeds a step budget, or that divide by zero when
 * no panic was planned, are regenerated from the next sub-seed.
 *
 * Plain C11 + POSIX (mkdir); no dependency on the compiler's sources.
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

/* ------------------------------------------------------------------------ */
/* Utilities                                                                */
/* ------------------------------------------------------------------------ */

static void die(const char *fmt, ...) {
    va_list ap;
    fputs("gen_legacy: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(2);
}

static void *xcalloc(size_t n, size_t size) {
    void *p = calloc(n ? n : 1, size ? size : 1);
    if (!p) die("out of memory");
    return p;
}

static void *xrealloc(void *p, size_t size) {
    p = realloc(p, size ? size : 1);
    if (!p) die("out of memory");
    return p;
}

/* Growable byte buffer. */
typedef struct Out {
    char *d;
    size_t n, cap;
} Out;

static void out_add(Out *o, const char *s, size_t n) {
    if (o->n + n + 1 > o->cap) {
        size_t cap = o->cap ? o->cap : 256;
        while (cap < o->n + n + 1) cap *= 2;
        o->d = xrealloc(o->d, cap);
        o->cap = cap;
    }
    if (n) memcpy(o->d + o->n, s, n);
    o->n += n;
    o->d[o->n] = '\0';
}

static void out_puts(Out *o, const char *s) { out_add(o, s, strlen(s)); }

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
static void out_printf(Out *o, const char *fmt, ...) {
    char tmp[256];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n < sizeof tmp) {
        out_add(o, tmp, (size_t)n);
    } else {
        char *big = xcalloc((size_t)n + 1, 1);
        va_start(ap, fmt);
        vsnprintf(big, (size_t)n + 1, fmt, ap);
        va_end(ap);
        out_add(o, big, (size_t)n);
        free(big);
    }
}

static void out_free(Out *o) {
    free(o->d);
    memset(o, 0, sizeof *o);
}

/* All AST memory of one program attempt; released in one go. */
typedef struct Pool {
    void **ptrs;
    size_t n, cap;
} Pool;

static void *pool_alloc(Pool *p, size_t size) {
    void *m = xcalloc(1, size);
    if (p->n == p->cap) {
        p->cap = p->cap ? p->cap * 2 : 256;
        p->ptrs = xrealloc(p->ptrs, p->cap * sizeof *p->ptrs);
    }
    p->ptrs[p->n++] = m;
    return m;
}

static char *pool_strdup(Pool *p, const char *s) {
    size_t n = strlen(s);
    char *d = pool_alloc(p, n + 1);
    memcpy(d, s, n);
    return d;
}

static void pool_release(Pool *p) {
    size_t i;
    for (i = 0; i < p->n; i++) free(p->ptrs[i]);
    free(p->ptrs);
    memset(p, 0, sizeof *p);
}

/* splitmix64: tiny, deterministic on every platform. */
typedef struct Rng {
    uint64_t s;
} Rng;

static uint64_t rng_next(Rng *r) {
    uint64_t z = (r->s += UINT64_C(0x9E3779B97F4A7C15));
    z = (z ^ (z >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94D049BB133111EB);
    return z ^ (z >> 31);
}

static uint32_t rng_below(Rng *r, uint32_t n) { return n ? (uint32_t)(rng_next(r) % n) : 0; }
static bool rng_pct(Rng *r, unsigned pct) { return rng_below(r, 100) < pct; }
static int64_t rng_range(Rng *r, int64_t lo, int64_t hi) { /* inclusive */
    return lo + (int64_t)(rng_next(r) % (uint64_t)(hi - lo + 1));
}

/* (int16_t)(v & 0xFFFF): what 1.x's SIPUSH kept of a literal. */
static int32_t trunc16(int64_t v) {
    uint32_t u = (uint32_t)((uint64_t)v & 0xFFFF);
    return u >= 0x8000 ? (int32_t)u - 0x10000 : (int32_t)u;
}

/* Two's-complement conversion without implementation-defined behaviour. */
static int32_t wrap32(uint32_t u) {
    if (u <= (uint32_t)INT32_MAX) return (int32_t)u;
    return (int32_t)(u - UINT32_C(2147483648)) + INT32_MIN;
}

/* ------------------------------------------------------------------------ */
/* Program model                                                            */
/* ------------------------------------------------------------------------ */

typedef enum AtomKind { AT_LIT, AT_VAR, AT_TRUE, AT_FALSE } AtomKind;

typedef struct Atom {
    AtomKind kind;
    int64_t lit; /* AT_LIT: the value as written */
    int var;     /* AT_VAR: index into Func.vars */
} Atom;

typedef enum Op { OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_EQ, OP_GT, OP_AND, OP_OR, OP_COUNT } Op;

static const char *const op_phrase[OP_COUNT] = {
    "GET UP", "GET DOWN", "YOU'RE FIRED", "HE HAD TO SPLIT", "I LET HIM GO",
    "YOU ARE NOT YOU YOU ARE ME", "LET OFF SOME STEAM BENNET", "KNOCK KNOCK", "CONSIDER THAT A DIVORCE",
};

typedef struct Step {
    Op op;
    Atom a;
} Step;

typedef enum StmtKind { SK_CHAIN, SK_PRINT, SK_PRINT_STR, SK_IF, SK_WHILE, SK_CALL, SK_READ, SK_RETURN } StmtKind;

typedef struct Stmt Stmt;

typedef struct Block {
    Stmt **items;
    size_t n, cap;
} Block;

struct Stmt {
    StmtKind kind;
    int target;       /* SK_CHAIN / SK_CALL / SK_READ: variable, -1 = none */
    Atom a;           /* chain init, print operand, if/while condition, return value */
    bool has_value;   /* SK_RETURN */
    Step *steps;      /* SK_CHAIN */
    size_t nsteps;
    const char *str;  /* SK_PRINT_STR */
    Block then_b, else_b;
    bool has_else;
    int callee;       /* SK_CALL: index into Prog.funcs */
    Atom *args;
    size_t nargs;
    bool paren;       /* SK_CALL: DO IT NOW f(a, b) (--ext) */
};

typedef struct Var {
    const char *name;
    bool param;
    bool reserved;    /* loop counter / condition, recursion depth: never a random target */
    bool has_init;    /* false: HEY CHRISTMAS TREE x with no YOU SET US UP (--ext) */
    Atom init;
} Var;

#define MAX_VARS 40   /* params + locals; 1.x allows 100 */
#define MAX_METHODS 5

typedef struct Func {
    const char *name; /* NULL for main */
    bool is_main;
    bool returns;
    int nparams;
    Var vars[MAX_VARS];
    int nvars;
    Block body;
    bool recursive;   /* vars[0] is the depth budget */
} Func;

typedef struct Prog {
    Func funcs[MAX_METHODS + 1]; /* [0] = main, then methods in call order */
    int nfuncs;
    int order[MAX_METHODS + 1];  /* source order */
    bool planned_panic;
} Prog;

typedef struct Config {
    uint64_t seed;
    unsigned count, start;
    const char *out_dir;
    const char *prefix;
    bool t1, ext, multi_read, quiet;
} Config;

/* Facts about one generated program (MANIFEST.tsv). */
typedef struct Facts {
    int reads;          /* read statements executed */
    bool wide_literal;  /* some literal outside [-32768, 32767] */
    bool int_min;       /* the literal -2147483648 */
    bool paren_call, bare_decl, bare_read, upper_names, c_names, shadow_names, crlf, no_final_eol;
    bool recursion;
    int exit_code;
    bool planned_panic;
} Facts;

/* ------------------------------------------------------------------------ */
/* Generator                                                                */
/* ------------------------------------------------------------------------ */

typedef struct Gen {
    const Config *cfg;
    Rng rng;
    Pool pool;
    Prog *p;
    Facts facts;
    /* current function */
    Func *fn;
    int fi;
    int frames;       /* JVM stack-map frames emitted so far in fn (source order) */
    bool at_frame;    /* the last thing emitted in fn is a label (frame) */
    int loops, loop_depth;
    int budget;       /* statements left for fn */
    int reads_planned;
} Gen;

/* Names. Legacy identifiers are [A-Za-z][A-Za-z0-9]*. */
static const char *const c_names[] = {
    "int", "double", "default", "main", "exit", "printf", "char", "return", "while", "if", "for",
    "switch", "case", "void", "static", "struct", "union", "long", "short", "unsigned", "signed",
    "const", "volatile", "register", "auto", "extern", "goto", "break", "continue", "do", "else",
    "enum", "float", "sizeof", "typedef", "inline", "restrict", "bool", "true", "false", "NULL",
    "EOF", "malloc", "free", "puts", "putchar", "getchar", "strlen", "memcpy", "abort", "signal",
    "errno", "stdin", "stdout", "stderr", "assert", "exp", "log", "sin", "time", "rand", "read",
    "write", "open", "close", "fflush", "atoi", "setjmp", "longjmp", "va", "FILE", "size",
};
/* Words of legacy phrases that are valid identifiers (§4.1 re-splitting). */
static const char *const upper_names[] = {
    "GET", "UP", "DOWN", "CHILL", "BULLSHIT", "IT", "NOW", "TALK", "HAND", "KNOCK", "ENOUGH", "DO", "ME", "YOU",
};
/* Method names the jar cannot use: main is special-cased by 1.x's
 * SymbolTable, and a static method with the descriptor of a final
 * java.lang.Object method fails class loading. */
static const char *const bad_method_names[] = {
    "main", "wait", "notify", "notifyAll", "getClass", "hashCode", "equals", "toString", "clone", "finalize",
};

#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))

static bool name_in(const char *name, const char *const *list, size_t n) {
    size_t i;
    for (i = 0; i < n; i++)
        if (strcmp(name, list[i]) == 0) return true;
    return false;
}

static const char *random_word(Gen *g) {
    static const char *const cons[] = {"b", "d", "f", "g", "k", "l", "m", "n", "p", "r", "s", "t", "v", "z", "ch", "sh", "tr"};
    static const char *const vows[] = {"a", "e", "i", "o", "u", "oo", "ar"};
    char buf[48];
    size_t len = 0;
    unsigned syl = 1 + rng_below(&g->rng, 3), i;
    buf[0] = '\0';
    for (i = 0; i < syl; i++) {
        const char *c = cons[rng_below(&g->rng, (uint32_t)COUNT_OF(cons))];
        const char *v = vows[rng_below(&g->rng, (uint32_t)COUNT_OF(vows))];
        len += (size_t)snprintf(buf + len, sizeof buf - len, "%s%s", c, v);
    }
    if (rng_pct(&g->rng, 20)) snprintf(buf + len, sizeof buf - len, "%u", rng_below(&g->rng, 100));
    if (rng_pct(&g->rng, 15)) buf[0] = (char)(buf[0] - 'a' + 'A'); /* camel-ish */
    return pool_strdup(&g->pool, buf);
}

static bool var_name_taken(const Func *f, const char *name) {
    int i;
    for (i = 0; i < f->nvars; i++)
        if (strcmp(f->vars[i].name, name) == 0) return true;
    return false;
}

/* A fresh variable/parameter name for f. Sometimes a C keyword or libc
 * name, an identifier spelled like a phrase word, or the name of a method
 * (W0205: methods and variables live in separate namespaces). */
static const char *fresh_var_name(Gen *g, Func *f) {
    int tries;
    for (tries = 0; tries < 200; tries++) {
        const char *name;
        unsigned r = rng_below(&g->rng, 100);
        bool upper = false, cname = false, shadow = false;
        if (r < 14) {
            name = c_names[rng_below(&g->rng, (uint32_t)COUNT_OF(c_names))];
            cname = true;
        } else if (r < 22) {
            name = upper_names[rng_below(&g->rng, (uint32_t)COUNT_OF(upper_names))];
            upper = true;
        } else if (r < 26 && g->p->nfuncs > 1) {
            name = g->p->funcs[1 + rng_below(&g->rng, (uint32_t)(g->p->nfuncs - 1))].name;
            shadow = true;
        } else {
            name = random_word(g);
        }
        if (var_name_taken(f, name)) continue;
        if (cname) g->facts.c_names = true;
        if (upper) g->facts.upper_names = true;
        if (shadow) g->facts.shadow_names = true;
        return name;
    }
    die("cannot find a fresh variable name");
    return NULL;
}

static const char *fresh_method_name(Gen *g, int upto) {
    int tries, i;
    for (tries = 0; tries < 200; tries++) {
        const char *name;
        bool clash = false;
        if (rng_pct(&g->rng, 25)) {
            name = c_names[rng_below(&g->rng, (uint32_t)COUNT_OF(c_names))];
        } else {
            name = random_word(g);
        }
        if (name_in(name, bad_method_names, COUNT_OF(bad_method_names))) continue;
        for (i = 1; i < upto; i++)
            if (strcmp(g->p->funcs[i].name, name) == 0) clash = true;
        if (clash) continue;
        if (name_in(name, c_names, COUNT_OF(c_names))) g->facts.c_names = true;
        return name;
    }
    die("cannot find a fresh method name");
    return NULL;
}

/* Literals. The default dialect stays inside 16 bits (so the program means
 * the same in every dialect and on the jar); --t1 and --ext go wide. */
static int64_t gen_literal(Gen *g) {
    unsigned r = rng_below(&g->rng, 100);
    int64_t v;
    if (r < 55) v = rng_range(&g->rng, -10, 10);
    else if (r < 80) v = rng_range(&g->rng, -1000, 1000);
    else if (r < 90 || !(g->cfg->t1 || g->cfg->ext)) v = rng_range(&g->rng, -32768, 32767);
    else if (r < 96) v = rng_range(&g->rng, -200000, 200000);
    else if (g->cfg->ext && r == 99 && rng_pct(&g->rng, 30)) v = INT32_MIN;
    else v = rng_range(&g->rng, INT32_MIN + 1, INT32_MAX);
    if (v < -32768 || v > 32767) {
        if (v == INT32_MIN) g->facts.int_min = true;
        else g->facts.wide_literal = true;
    }
    return v;
}

static Atom atom_lit(int64_t v) {
    Atom a;
    memset(&a, 0, sizeof a);
    a.kind = AT_LIT;
    a.lit = v;
    return a;
}

static Atom atom_var(int v) {
    Atom a;
    memset(&a, 0, sizeof a);
    a.kind = AT_VAR;
    a.var = v;
    return a;
}

/* Any operand: a variable of fn (only those below `limit`), a literal or a
 * boolean. */
static Atom gen_atom_upto(Gen *g, int limit) {
    unsigned r = rng_below(&g->rng, 100);
    if (r < 55 && limit > 0) return atom_var((int)rng_below(&g->rng, (uint32_t)limit));
    if (r < 92) return atom_lit(gen_literal(g));
    {
        Atom a = atom_lit(0);
        a.kind = rng_pct(&g->rng, 50) ? AT_TRUE : AT_FALSE;
        return a;
    }
}

static Atom gen_atom(Gen *g) { return gen_atom_upto(g, g->fn->nvars); }

/* A new local in fn's prologue. */
static int new_var(Gen *g, bool reserved, bool random_init) {
    Func *f = g->fn;
    Var *v;
    if (f->nvars >= MAX_VARS) return -1;
    v = &f->vars[f->nvars];
    memset(v, 0, sizeof *v);
    v->name = fresh_var_name(g, f);
    v->reserved = reserved;
    v->has_init = true;
    v->init = random_init ? gen_atom_upto(g, f->nvars) : atom_lit(0);
    if (g->cfg->ext && random_init && rng_pct(&g->rng, 15)) {
        v->has_init = false; /* HEY CHRISTMAS TREE x alone: zero */
        g->facts.bare_decl = true;
    }
    return f->nvars++;
}

/* A variable that random statements may assign. */
static int pick_target(Gen *g) {
    Func *f = g->fn;
    int cand[MAX_VARS], n = 0, i;
    for (i = 0; i < f->nvars; i++)
        if (!f->vars[i].reserved) cand[n++] = i;
    if (n == 0 || (rng_pct(&g->rng, 8) && f->nvars < MAX_VARS - 8)) {
        int v = new_var(g, false, true);
        if (v >= 0) return v;
    }
    if (n == 0) die("no assignable variable");
    return cand[rng_below(&g->rng, (uint32_t)n)];
}

static Stmt *new_stmt(Gen *g, StmtKind k) {
    Stmt *s = pool_alloc(&g->pool, sizeof *s);
    s->kind = k;
    s->target = -1;
    s->callee = -1;
    return s;
}

static void block_push(Gen *g, Block *b, Stmt *s) {
    if (b->n == b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 8;
        Stmt **items = pool_alloc(&g->pool, cap * sizeof *items);
        if (b->n) memcpy(items, b->items, b->n * sizeof *items);
        b->items = items;
        b->cap = cap;
    }
    b->items[b->n++] = s;
}

static Stmt *make_chain(Gen *g, int target, Atom init, size_t nsteps) {
    Stmt *s = new_stmt(g, SK_CHAIN);
    s->target = target;
    s->a = init;
    s->nsteps = nsteps;
    s->steps = nsteps ? pool_alloc(&g->pool, nsteps * sizeof *s->steps) : NULL;
    return s;
}

/* Book-keeping that mirrors where 1.x emits stack-map frames. */
static void note_chain_frames(Gen *g, const Stmt *s) {
    size_t i;
    for (i = 0; i < s->nsteps; i++)
        if (s->steps[i].op >= OP_EQ) g->frames++;
    g->at_frame = false;
}

static void push_simple(Gen *g, Block *b, Stmt *s) {
    block_push(g, b, s);
    if (s->kind == SK_CHAIN) note_chain_frames(g, s);
    else g->at_frame = false;
}

static Stmt *gen_random_chain(Gen *g) {
    size_t n = rng_below(&g->rng, 6), i;
    Stmt *s = make_chain(g, pick_target(g), gen_atom(g), n);
    for (i = 0; i < n; i++) {
        unsigned r = rng_below(&g->rng, 100);
        Op op;
        if (r < 18) op = OP_ADD;
        else if (r < 32) op = OP_SUB;
        else if (r < 46) op = OP_MUL;
        else if (r < 56) op = OP_DIV;
        else if (r < 64) op = OP_MOD;
        else if (r < 74) op = OP_EQ;
        else if (r < 84) op = OP_GT;
        else if (r < 92) op = OP_AND;
        else op = OP_OR;
        s->steps[i].op = op;
        if ((op == OP_DIV || op == OP_MOD) && rng_pct(&g->rng, 70)) {
            int64_t v;
            do v = gen_literal(g);
            while (v == 0 || (g->cfg->t1 && trunc16(v) == 0));
            s->steps[i].a = atom_lit(v);
        } else {
            s->steps[i].a = gen_atom(g);
        }
    }
    return s;
}

static const char *gen_string(Gen *g) {
    static const char *const canned[] = {
        "", "hello world", "GET UP", "CHILL", "// not a comment", "100% %d %s", "I'll be back",
        "YOU HAVE BEEN TERMINATED", "a  b   c", "@NO PROBLEMO", "-1", "it's showtime", " leading", "trailing ",
    };
    static const char charset[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 .,!?:;'-+*/=()#$%&<>[]{}|~^_`@";
    char buf[40];
    unsigned n, i;
    if (rng_pct(&g->rng, 30)) return canned[rng_below(&g->rng, (uint32_t)COUNT_OF(canned))];
    n = rng_below(&g->rng, 30);
    for (i = 0; i < n; i++) buf[i] = charset[rng_below(&g->rng, (uint32_t)(sizeof charset - 1))];
    buf[n] = '\0';
    return pool_strdup(&g->pool, buf);
}

static bool may_return_early(const Gen *g) {
    int i, locals = 0;
    /* 1.x rejected every I'LL BE BACK in main (ReturnNode looked up a method
     * named after the class: METHOD: <class> NOT DECLARED!); --std=t1 says
     * E0109. Only --ext programs (default dialect) return from main. */
    if (g->fn->is_main && !g->cfg->ext) return false;
    for (i = 0; i < g->fn->nvars; i++)
        if (!g->fn->vars[i].param) locals++;
    /* The F_SAME frame after a return copies the previous frame; before the
     * first explicit frame that is the method's initial frame (parameters
     * only, or main's String[]), which would not match the later labels. */
    return g->frames > 0 || locals == 0;
}

static Stmt *make_return(Gen *g) {
    Stmt *s = new_stmt(g, SK_RETURN);
    s->has_value = g->fn->returns;
    if (s->has_value) s->a = gen_atom(g);
    return s;
}

static void gen_block(Gen *g, Block *b, int n, int depth, bool branch);

static void gen_call(Gen *g, Block *b, int callee, bool self, int depth_var) {
    Func *cf = &g->p->funcs[callee];
    Stmt *s = new_stmt(g, SK_CALL);
    int i;
    s->callee = callee;
    s->nargs = (size_t)cf->nparams;
    s->args = s->nargs ? pool_alloc(&g->pool, s->nargs * sizeof *s->args) : NULL;
    for (i = 0; i < cf->nparams; i++) {
        if (i == 0 && cf->recursive) s->args[i] = self ? atom_var(depth_var) : atom_lit(rng_range(&g->rng, 0, 3));
        else s->args[i] = gen_atom(g);
    }
    if (cf->returns && rng_pct(&g->rng, 70)) s->target = pick_target(g);
    /* (cleared again by drop_shadowed_paren_calls when a variable of this
     * function declared later turns out to have the callee's name: E0208) */
    s->paren = g->cfg->ext && rng_pct(&g->rng, 30);
    push_simple(g, b, s);
}

static void gen_read(Gen *g, Block *b) {
    Stmt *s = new_stmt(g, SK_READ);
    if (g->cfg->ext && rng_pct(&g->rng, 15)) g->facts.bare_read = true;
    else s->target = pick_target(g);
    g->reads_planned++;
    push_simple(g, b, s);
}

static void gen_if(Gen *g, Block *b, int depth) {
    Stmt *s = new_stmt(g, SK_IF);
    unsigned r = rng_below(&g->rng, 100);
    if (r < 60 && g->fn->nvars) s->a = atom_var((int)rng_below(&g->rng, (uint32_t)g->fn->nvars));
    else if (r < 85) s->a = atom_lit(rng_range(&g->rng, -2, 2));
    else s->a = gen_atom(g);
    block_push(g, b, s);
    g->at_frame = false; /* condition load + IFEQ */
    gen_block(g, &s->then_b, (int)rng_below(&g->rng, 3) + 1, depth + 1, true);
    g->frames++; /* falseLabel: F_FULL */
    g->at_frame = true;
    if (rng_pct(&g->rng, 55)) {
        s->has_else = true;
        gen_block(g, &s->else_b, (int)rng_below(&g->rng, 3), depth + 1, true);
    }
    g->frames++; /* conclude: F_SAME */
    g->at_frame = true;
}

static void gen_filler(Gen *g, Block *b) {
    if (rng_pct(&g->rng, 50)) {
        Stmt *s = new_stmt(g, SK_PRINT_STR);
        s->str = gen_string(g);
        push_simple(g, b, s);
    } else {
        push_simple(g, b, gen_random_chain(g));
    }
}

static void gen_while(Gen *g, Block *b, int depth) {
    unsigned pattern = rng_below(&g->rng, 100);
    int ctr = -1, cnd = -1;
    int64_t bound = rng_range(&g->rng, 0, 4);
    Stmt *w;
    if (pattern >= 92) {
        /* never entered: STICK AROUND @I LIED / 0 */
        if (g->at_frame) gen_filler(g, b);
        w = new_stmt(g, SK_WHILE);
        if (rng_pct(&g->rng, 50)) w->a.kind = AT_FALSE;
        else w->a = atom_lit(0);
        block_push(g, b, w);
        g->frames++;
        g->at_frame = false;
        g->loops++;
        g->loop_depth++;
        gen_block(g, &w->then_b, (int)rng_below(&g->rng, 3), depth + 1, false);
        g->loop_depth--;
        g->frames++;
        g->at_frame = true;
        return;
    }
    ctr = new_var(g, true, false);
    if (ctr < 0) {
        gen_filler(g, b);
        return;
    }
    if (pattern < 55) {
        /* count up: cnd = bound > ctr */
        cnd = new_var(g, true, false);
        if (cnd < 0) {
            gen_filler(g, b);
            return;
        }
        push_simple(g, b, make_chain(g, ctr, atom_lit(0), 0));
        {
            Stmt *c = make_chain(g, cnd, atom_lit(bound), 1);
            c->steps[0].op = OP_GT;
            c->steps[0].a = atom_var(ctr);
            push_simple(g, b, c);
        }
    } else {
        /* count down on int truthiness: STICK AROUND ctr */
        push_simple(g, b, make_chain(g, ctr, atom_lit(bound), 0));
    }
    if (g->at_frame) gen_filler(g, b); /* never true here, kept for clarity */
    w = new_stmt(g, SK_WHILE);
    w->a = atom_var(cnd >= 0 ? cnd : ctr);
    block_push(g, b, w);
    g->frames++; /* loopStart: F_FULL */
    g->at_frame = false;
    g->loops++;
    g->loop_depth++;
    gen_block(g, &w->then_b, (int)rng_below(&g->rng, 3) + 1, depth + 1, false);
    if (cnd >= 0) {
        Stmt *inc = make_chain(g, ctr, atom_var(ctr), 1), *c;
        inc->steps[0].op = OP_ADD;
        inc->steps[0].a = atom_lit(1);
        push_simple(g, &w->then_b, inc);
        c = make_chain(g, cnd, atom_lit(bound), 1);
        c->steps[0].op = OP_GT;
        c->steps[0].a = atom_var(ctr);
        push_simple(g, &w->then_b, c);
    } else {
        Stmt *dec = make_chain(g, ctr, atom_var(ctr), 1);
        dec->steps[0].op = OP_SUB;
        dec->steps[0].a = atom_lit(1);
        push_simple(g, &w->then_b, dec);
    }
    g->loop_depth--;
    g->frames++; /* loopEnd: F_SAME */
    g->at_frame = true;
}

/* The recursion guard of a recursive method (vars[0] = depth d):
 *   rc = d > 0 ; if rc: dm = d - 1 ; [r =] self(dm, ...) ... */
static void gen_recursion_guard(Gen *g, Block *b, int depth) {
    int rc = new_var(g, true, false), dm = new_var(g, true, false);
    Stmt *c, *s;
    if (rc < 0 || dm < 0) return;
    c = make_chain(g, rc, atom_var(0), 1);
    c->steps[0].op = OP_GT;
    c->steps[0].a = atom_lit(0);
    push_simple(g, b, c);
    s = new_stmt(g, SK_IF);
    s->a = atom_var(rc);
    block_push(g, b, s);
    g->at_frame = false;
    c = make_chain(g, dm, atom_var(0), 1);
    c->steps[0].op = OP_SUB;
    c->steps[0].a = atom_lit(1);
    push_simple(g, &s->then_b, c);
    gen_call(g, &s->then_b, g->fi, true, dm);
    if (rng_pct(&g->rng, 50)) gen_block(g, &s->then_b, (int)rng_below(&g->rng, 2) + 1, depth + 1, false);
    if (rng_pct(&g->rng, 35)) gen_call(g, &s->then_b, g->fi, true, dm);
    if (rng_pct(&g->rng, 25) && may_return_early(g)) block_push(g, &s->then_b, make_return(g));
    g->frames++;
    g->at_frame = true;
    if (rng_pct(&g->rng, 50)) {
        s->has_else = true;
        gen_block(g, &s->else_b, (int)rng_below(&g->rng, 3), depth + 1, true);
    }
    g->frames++;
    g->at_frame = true;
    g->facts.recursion = true;
}

static void gen_stmt(Gen *g, Block *b, int depth) {
    unsigned r;
    bool can_call = g->fi + 1 < g->p->nfuncs;
    bool can_read = g->fn->is_main && depth == 0 && g->reads_planned == 0;
    if (g->cfg->multi_read || g->cfg->ext) can_read = g->reads_planned < 4 && (g->fn->is_main || g->cfg->ext);
    for (;;) {
        r = rng_below(&g->rng, 100);
        if (r < 34) {
            push_simple(g, b, gen_random_chain(g));
        } else if (r < 44) {
            Stmt *s = new_stmt(g, SK_PRINT);
            s->a = gen_atom(g);
            push_simple(g, b, s);
        } else if (r < 52) {
            Stmt *s = new_stmt(g, SK_PRINT_STR);
            s->str = gen_string(g);
            push_simple(g, b, s);
        } else if (r < 63) {
            if (depth >= 3) continue;
            gen_if(g, b, depth);
        } else if (r < 71) {
            if (depth >= 3 || g->loop_depth >= 2 || g->loops >= 3) continue;
            if (g->at_frame) gen_filler(g, b);
            gen_while(g, b, depth);
        } else if (r < 93) {
            int callee;
            if (!can_call) continue;
            callee = g->fi + 1 + (int)rng_below(&g->rng, (uint32_t)(g->p->nfuncs - g->fi - 1));
            gen_call(g, b, callee, false, -1);
        } else {
            if (!can_read) continue;
            gen_read(g, b);
        }
        return;
    }
}

static void gen_block(Gen *g, Block *b, int n, int depth, bool branch) {
    int i;
    for (i = 0; i < n && g->budget > 0; i++) {
        g->budget--;
        gen_stmt(g, b, depth);
    }
    if (branch && rng_pct(&g->rng, 12) && may_return_early(g)) block_push(g, b, make_return(g));
}

/* DO IT NOW f(a, b) looks up values first (E0208 if f names a variable of
 * the function), so only keep the paren form where no variable is named f. */
static void drop_shadowed_paren_calls(Gen *g, const Block *b) {
    size_t i;
    for (i = 0; i < b->n; i++) {
        Stmt *s = b->items[i];
        if (s->kind == SK_CALL && s->paren) {
            if (var_name_taken(g->fn, g->p->funcs[s->callee].name)) s->paren = false;
            else g->facts.paren_call = true;
        }
        drop_shadowed_paren_calls(g, &s->then_b);
        drop_shadowed_paren_calls(g, &s->else_b);
    }
}

static void gen_function(Gen *g, int fi) {
    Func *f = &g->p->funcs[fi];
    int nlocals, i, guard_at = -1, n_top;
    g->fn = f;
    g->fi = fi;
    g->frames = 0;
    g->at_frame = false;
    g->loops = g->loop_depth = 0;
    g->budget = 28;
    nlocals = 1 + (int)rng_below(&g->rng, 5);
    for (i = 0; i < nlocals; i++) new_var(g, false, true);
    n_top = 2 + (int)rng_below(&g->rng, 8);
    if (f->recursive) guard_at = (int)rng_below(&g->rng, (uint32_t)n_top + 1);
    for (i = 0; i <= n_top; i++) {
        if (i == guard_at) gen_recursion_guard(g, &f->body, 0);
        if (i < n_top && g->budget > 0) {
            g->budget--;
            gen_stmt(g, &f->body, 0);
        }
    }
    if (f->is_main && g->p->planned_panic) {
        /* x = atom / 0 (or % 0) somewhere at the end of main */
        Stmt *s = make_chain(g, pick_target(g), gen_atom(g), 1);
        s->steps[0].op = rng_pct(&g->rng, 50) ? OP_DIV : OP_MOD;
        s->steps[0].a = atom_lit(0);
        push_simple(g, &f->body, s);
        if (rng_pct(&g->rng, 50)) {
            Stmt *p = new_stmt(g, SK_PRINT_STR);
            p->str = "never printed";
            push_simple(g, &f->body, p);
        }
    }
    /* (the random draw is kept for main without --ext, so the other
     * programs of a seed do not change; see may_return_early) */
    if ((f->returns ? rng_pct(&g->rng, 80) : rng_pct(&g->rng, f->is_main ? 5 : 15)) &&
        !(f->is_main && !g->cfg->ext))
        block_push(g, &f->body, make_return(g));
    drop_shadowed_paren_calls(g, &f->body);
}

static void gen_program(Gen *g) {
    Prog *p = g->p;
    int nm, i;
    unsigned r = rng_below(&g->rng, 100);
    nm = r < 10 ? 0 : r < 30 ? 1 : r < 55 ? 2 : r < 75 ? 3 : r < 90 ? 4 : 5;
    p->nfuncs = 1 + nm;
    p->funcs[0].is_main = true;
    for (i = 1; i <= nm; i++) {
        Func *f = &p->funcs[i];
        f->name = fresh_method_name(g, i);
        f->returns = rng_pct(&g->rng, 70);
        f->nparams = (int)rng_below(&g->rng, 5);
        f->recursive = f->nparams > 0 && rng_pct(&g->rng, 35);
    }
    /* parameter names need the method names (shadowing), so a second pass */
    for (i = 1; i <= nm; i++) {
        Func *f = &p->funcs[i];
        int k;
        for (k = 0; k < f->nparams; k++) {
            Var *v = &f->vars[f->nvars];
            memset(v, 0, sizeof *v);
            v->name = fresh_var_name(g, f);
            v->param = true;
            v->reserved = f->recursive && k == 0;
            f->nvars++;
        }
    }
    p->planned_panic = rng_pct(&g->rng, 4);
    for (i = 0; i < p->nfuncs; i++) gen_function(g, i);
    /* source order: methods shuffled, main anywhere */
    for (i = 0; i < p->nfuncs; i++) p->order[i] = i;
    for (i = p->nfuncs - 1; i > 0; i--) {
        int j = (int)rng_below(&g->rng, (uint32_t)i + 1), t = p->order[i];
        p->order[i] = p->order[j];
        p->order[j] = t;
    }
}

/* ------------------------------------------------------------------------ */
/* Reference interpreter                                                    */
/* ------------------------------------------------------------------------ */

typedef enum XStatus { X_OK, X_RETURN, X_PANIC, X_BUDGET } XStatus;

typedef struct Interp {
    const Config *cfg;
    const Prog *p;
    Out out;
    unsigned long steps, max_steps;
    int depth;
    /* input: values are produced on demand from their own stream */
    Rng in_rng;
    Out input;
    int reads;
} Interp;

static int32_t lit_value(const Config *cfg, int64_t v) {
    if (cfg->t1 && v != INT32_MIN) return trunc16(v);
    return (int32_t)v;
}

static int32_t atom_value(const Interp *it, const int32_t *frame, const Atom *a) {
    switch (a->kind) {
    case AT_LIT: return lit_value(it->cfg, a->lit);
    case AT_VAR: return frame[a->var];
    case AT_TRUE: return 1;
    case AT_FALSE: return 0;
    }
    return 0;
}

/* false: division by zero (JVM ArithmeticException / our panic) */
static bool apply_op(Op op, int32_t a, int32_t b, int32_t *res) {
    switch (op) {
    case OP_ADD: *res = wrap32((uint32_t)a + (uint32_t)b); return true;
    case OP_SUB: *res = wrap32((uint32_t)a - (uint32_t)b); return true;
    case OP_MUL: *res = wrap32((uint32_t)a * (uint32_t)b); return true;
    case OP_DIV:
        if (b == 0) return false;
        *res = (a == INT32_MIN && b == -1) ? INT32_MIN : a / b;
        return true;
    case OP_MOD:
        if (b == 0) return false;
        *res = b == -1 ? 0 : a % b;
        return true;
    case OP_EQ: *res = a == b; return true;
    case OP_GT: *res = a > b; return true;
    case OP_AND: *res = a != 0 && b != 0; return true;
    case OP_OR: *res = a != 0 || b != 0; return true;
    case OP_COUNT: break;
    }
    return false;
}

static int32_t read_value(Interp *it) {
    int64_t v;
    unsigned r = rng_below(&it->in_rng, 100);
    bool ext = it->cfg->ext;
    if (r < 60) v = rng_range(&it->in_rng, -100, 100);
    else if (r < 85) v = rng_range(&it->in_rng, -40000, 40000);
    else v = rng_range(&it->in_rng, INT32_MIN, INT32_MAX);
    /* separator before the token */
    if (it->input.n > 0) {
        static const char *const seps[] = {"\n", " ", "\t", "  \n", "\n\n"};
        out_puts(&it->input, ext ? seps[rng_below(&it->in_rng, 5)] : "\n");
    } else if (ext && rng_pct(&it->in_rng, 20)) {
        out_puts(&it->input, rng_pct(&it->in_rng, 50) ? "  " : "\n");
    }
    if (v >= 0 && ext && rng_pct(&it->in_rng, 15)) out_puts(&it->input, "+");
    out_printf(&it->input, "%" PRId64, v);
    it->reads++;
    return (int32_t)v;
}

static XStatus call_func(Interp *it, int fi, const int32_t *args, int32_t *ret);

static XStatus exec_block(Interp *it, const Func *f, int32_t *frame, const Block *b, int32_t *ret) {
    size_t i;
    for (i = 0; i < b->n; i++) {
        const Stmt *s = b->items[i];
        XStatus st;
        if (++it->steps > it->max_steps || it->out.n > 65536) return X_BUDGET;
        switch (s->kind) {
        case SK_CHAIN: {
            int32_t acc = atom_value(it, frame, &s->a);
            size_t k;
            for (k = 0; k < s->nsteps; k++) {
                it->steps++;
                if (!apply_op(s->steps[k].op, acc, atom_value(it, frame, &s->steps[k].a), &acc)) return X_PANIC;
            }
            frame[s->target] = acc;
            break;
        }
        case SK_PRINT:
            out_printf(&it->out, "%" PRId32 "\n", atom_value(it, frame, &s->a));
            break;
        case SK_PRINT_STR:
            out_puts(&it->out, s->str);
            out_puts(&it->out, "\n");
            break;
        case SK_IF:
            st = exec_block(it, f, frame, atom_value(it, frame, &s->a) != 0 ? &s->then_b : &s->else_b, ret);
            if (st != X_OK) return st;
            break;
        case SK_WHILE:
            while (atom_value(it, frame, &s->a) != 0) {
                st = exec_block(it, f, frame, &s->then_b, ret);
                if (st != X_OK) return st;
                if (++it->steps > it->max_steps) return X_BUDGET;
            }
            break;
        case SK_CALL: {
            int32_t args[MAX_VARS], r = 0;
            size_t k;
            for (k = 0; k < s->nargs; k++) args[k] = atom_value(it, frame, &s->args[k]);
            st = call_func(it, s->callee, args, &r);
            if (st != X_OK) return st;
            if (s->target >= 0) frame[s->target] = r;
            break;
        }
        case SK_READ: {
            int32_t v = read_value(it);
            if (s->target >= 0) frame[s->target] = v;
            break;
        }
        case SK_RETURN:
            if (s->has_value) *ret = atom_value(it, frame, &s->a);
            return X_RETURN;
        }
    }
    return X_OK;
}

static XStatus call_func(Interp *it, int fi, const int32_t *args, int32_t *ret) {
    const Func *f = &it->p->funcs[fi];
    int32_t frame[MAX_VARS];
    int i;
    XStatus st;
    if (++it->depth > 64) return X_BUDGET;
    memset(frame, 0, sizeof frame);
    for (i = 0; i < f->nparams; i++) frame[i] = args[i];
    for (i = f->nparams; i < f->nvars; i++)
        frame[i] = f->vars[i].has_init ? atom_value(it, frame, &f->vars[i].init) : 0;
    *ret = 1; /* ICONST_1/IRETURN when a non-void method falls off its end */
    st = exec_block(it, f, frame, &f->body, ret);
    it->depth--;
    if (st == X_RETURN) st = X_OK;
    return st;
}

/* ------------------------------------------------------------------------ */
/* Source printer                                                           */
/* ------------------------------------------------------------------------ */

typedef struct Printer {
    Out *o;
    Rng rng;           /* formatting choices only */
    const Prog *p;
    const Func *f;
    const char *indent;
    const char *eol;
    int level;
} Printer;

static void pr_begin(Printer *pr) {
    int i;
    for (i = 0; i < pr->level; i++) out_puts(pr->o, pr->indent);
}

static void pr_end(Printer *pr) {
    unsigned r = rng_below(&pr->rng, 100);
    if (r < 2) out_puts(pr->o, " ");
    else if (r < 3) out_puts(pr->o, "\t");
    out_puts(pr->o, pr->eol);
    if (rng_pct(&pr->rng, 4)) out_puts(pr->o, pr->eol); /* blank line */
}

/* Blank(s) between a keyword phrase and its operand(s). */
static void pr_sep(Printer *pr) {
    unsigned r = rng_below(&pr->rng, 100);
    out_puts(pr->o, r < 94 ? " " : r < 97 ? "  " : "\t");
}

static void pr_atom(Printer *pr, const Atom *a) {
    switch (a->kind) {
    case AT_LIT: out_printf(pr->o, "%" PRId64, a->lit); break;
    case AT_VAR: out_puts(pr->o, pr->f->vars[a->var].name); break;
    case AT_TRUE: out_puts(pr->o, "@NO PROBLEMO"); break;
    case AT_FALSE: out_puts(pr->o, "@I LIED"); break;
    }
}

static void pr_line_atom(Printer *pr, const char *phrase, const Atom *a) {
    pr_begin(pr);
    out_puts(pr->o, phrase);
    pr_sep(pr);
    pr_atom(pr, a);
    pr_end(pr);
}

static void pr_line_name(Printer *pr, const char *phrase, const char *name) {
    pr_begin(pr);
    out_puts(pr->o, phrase);
    pr_sep(pr);
    out_puts(pr->o, name);
    pr_end(pr);
}

static void pr_line(Printer *pr, const char *text) {
    pr_begin(pr);
    out_puts(pr->o, text);
    pr_end(pr);
}

static void pr_block(Printer *pr, const Block *b);

static void pr_stmt(Printer *pr, const Stmt *s) {
    size_t k;
    switch (s->kind) {
    case SK_CHAIN:
        pr_line_name(pr, "GET TO THE CHOPPER", pr->f->vars[s->target].name);
        pr_line_atom(pr, "HERE IS MY INVITATION", &s->a);
        for (k = 0; k < s->nsteps; k++) pr_line_atom(pr, op_phrase[s->steps[k].op], &s->steps[k].a);
        pr_line(pr, "ENOUGH TALK");
        break;
    case SK_PRINT: pr_line_atom(pr, "TALK TO THE HAND", &s->a); break;
    case SK_PRINT_STR:
        pr_begin(pr);
        out_puts(pr->o, "TALK TO THE HAND");
        pr_sep(pr);
        out_printf(pr->o, "\"%s\"", s->str);
        pr_end(pr);
        break;
    case SK_IF:
        pr_line_atom(pr, "BECAUSE I'M GOING TO SAY PLEASE", &s->a);
        pr->level++;
        pr_block(pr, &s->then_b);
        pr->level--;
        if (s->has_else) {
            pr_line(pr, "BULLSHIT");
            pr->level++;
            pr_block(pr, &s->else_b);
            pr->level--;
        }
        pr_line(pr, "YOU HAVE NO RESPECT FOR LOGIC");
        break;
    case SK_WHILE:
        pr_line_atom(pr, "STICK AROUND", &s->a);
        pr->level++;
        pr_block(pr, &s->then_b);
        pr->level--;
        pr_line(pr, "CHILL");
        break;
    case SK_CALL: {
        const Func *cf = &pr->p->funcs[s->callee];
        if (s->target >= 0) pr_line_name(pr, "GET YOUR ASS TO MARS", pr->f->vars[s->target].name);
        pr_begin(pr);
        out_puts(pr->o, "DO IT NOW");
        pr_sep(pr);
        out_puts(pr->o, cf->name);
        if (s->paren) {
            out_puts(pr->o, "(");
            for (k = 0; k < s->nargs; k++) {
                if (k) out_puts(pr->o, rng_pct(&pr->rng, 80) ? ", " : ",");
                pr_atom(pr, &s->args[k]);
            }
            out_puts(pr->o, ")");
        } else {
            for (k = 0; k < s->nargs; k++) {
                pr_sep(pr);
                pr_atom(pr, &s->args[k]);
            }
        }
        pr_end(pr);
        break;
    }
    case SK_READ:
        if (s->target >= 0) pr_line_name(pr, "GET YOUR ASS TO MARS", pr->f->vars[s->target].name);
        pr_line(pr, "DO IT NOW");
        pr_line(pr, "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY");
        break;
    case SK_RETURN:
        if (s->has_value) pr_line_atom(pr, "I'LL BE BACK", &s->a);
        else pr_line(pr, "I'LL BE BACK");
        break;
    }
}

static void pr_block(Printer *pr, const Block *b) {
    size_t i;
    for (i = 0; i < b->n; i++) pr_stmt(pr, b->items[i]);
}

static void pr_function(Printer *pr, const Func *f, bool last) {
    int i;
    pr->f = f;
    pr->level = 0;
    if (f->is_main) {
        pr_line(pr, "IT'S SHOWTIME");
    } else {
        pr_line_name(pr, "LISTEN TO ME VERY CAREFULLY", f->name);
        for (i = 0; i < f->nparams; i++)
            pr_line_name(pr, "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE", f->vars[i].name);
        if (f->returns) pr_line(pr, "GIVE THESE PEOPLE AIR");
    }
    pr->level = 1;
    for (i = f->nparams; i < f->nvars; i++) {
        const Var *v = &f->vars[i];
        pr_line_name(pr, "HEY CHRISTMAS TREE", v->name);
        if (v->has_init) pr_line_atom(pr, "YOU SET US UP", &v->init);
    }
    pr_block(pr, &f->body);
    pr->level = 0;
    /* The closer: no trailing blanks, and maybe no final newline. */
    out_puts(pr->o, f->is_main ? "YOU HAVE BEEN TERMINATED" : "HASTA LA VISTA, BABY");
    if (!last || rng_pct(&pr->rng, 90)) {
        out_puts(pr->o, pr->eol);
        if (!last && rng_pct(&pr->rng, 50)) out_puts(pr->o, pr->eol);
    }
}

/* ------------------------------------------------------------------------ */
/* Driver                                                                   */
/* ------------------------------------------------------------------------ */

static bool write_bytes(const char *path, const char *data, size_t n) {
    FILE *f = fopen(path, "wb");
    bool ok;
    if (!f) return false;
    ok = fwrite(data, 1, n, f) == n;
    ok = fclose(f) == 0 && ok;
    return ok;
}

static void write_or_die(const char *dir, const char *name, const char *ext, const char *data, size_t n) {
    char path[4096];
    if ((size_t)snprintf(path, sizeof path, "%s/%s%s", dir, name, ext) >= sizeof path) die("path too long");
    if (!write_bytes(path, data ? data : "", n)) die("cannot write %s: %s", path, strerror(errno));
}

/* mkdir -p */
static void make_dirs(const char *dir) {
    char path[4096];
    size_t i, n = strlen(dir);
    if (n == 0 || n >= sizeof path) die("bad output directory '%s'", dir);
    memcpy(path, dir, n + 1);
    for (i = 1; i <= n; i++) {
        if (path[i] == '/' || path[i] == '\0') {
            char c = path[i];
            path[i] = '\0';
            if (mkdir(path, 0777) != 0 && errno != EEXIST) die("cannot create %s: %s", path, strerror(errno));
            path[i] = c;
        }
    }
}

static uint64_t mix_seed(uint64_t seed, uint64_t index, uint64_t attempt, uint64_t flags) {
    Rng r;
    r.s = seed ^ (index * UINT64_C(0xD1B54A32D192ED03)) ^ (attempt * UINT64_C(0x8CB92BA72F3D8DD7)) ^
          (flags * UINT64_C(0x9E6F1D9A3C2B4E57));
    rng_next(&r);
    return rng_next(&r);
}

/* Generate program `index`. Returns its manifest line in `manifest`. */
static void generate_one(const Config *cfg, unsigned index, Out *manifest) {
    unsigned attempt;
    uint64_t flags = (uint64_t)cfg->t1 | (uint64_t)cfg->ext << 1 | (uint64_t)cfg->multi_read << 2;
    char name[64];
    snprintf(name, sizeof name, "%s%06u", cfg->prefix, index);
    for (attempt = 0; attempt < 1000; attempt++) {
        Gen g;
        Prog *p = xcalloc(1, sizeof *p);
        Interp it;
        XStatus st;
        int32_t ret = 0;
        Out src = {0};
        Printer pr;
        int i;
        bool crlf;

        memset(&g, 0, sizeof g);
        g.cfg = cfg;
        g.rng.s = mix_seed(cfg->seed, index, attempt, flags);
        g.p = p;
        gen_program(&g);

        memset(&it, 0, sizeof it);
        it.cfg = cfg;
        it.p = p;
        it.max_steps = 200000;
        it.in_rng.s = rng_next(&g.rng);
        st = call_func(&it, 0, NULL, &ret);
        if (st == X_BUDGET || (st == X_PANIC && !p->planned_panic && !rng_pct(&g.rng, 12)) ||
            (st != X_PANIC && p->planned_panic) || (it.reads > 1 && !(cfg->multi_read || cfg->ext))) {
            out_free(&it.out);
            out_free(&it.input);
            pool_release(&g.pool);
            free(p);
            continue;
        }
        g.facts.exit_code = st == X_PANIC ? 1 : 0;
        g.facts.planned_panic = p->planned_panic;
        g.facts.reads = it.reads;

        /* print */
        memset(&pr, 0, sizeof pr);
        pr.o = &src;
        pr.rng.s = rng_next(&g.rng);
        pr.p = p;
        {
            static const char *const indents[] = {"", "\t", "  ", "    "};
            pr.indent = indents[rng_below(&pr.rng, 4)];
        }
        crlf = rng_pct(&pr.rng, 3);
        pr.eol = crlf ? "\r\n" : "\n";
        g.facts.crlf = crlf;
        for (i = 0; i < p->nfuncs; i++) pr_function(&pr, &p->funcs[p->order[i]], i == p->nfuncs - 1);
        g.facts.no_final_eol = src.n > 0 && src.d[src.n - 1] != '\n';
        if (it.reads > 0 && cfg->ext && rng_pct(&pr.rng, 70)) out_puts(&it.input, "\n");
        else if (it.reads > 0 && !cfg->ext) out_puts(&it.input, "\n");

        write_or_die(cfg->out_dir, name, ".arnoldc", src.d, src.n);
        write_or_die(cfg->out_dir, name, ".out", it.out.d, it.out.n);
        if (it.reads > 0) write_or_die(cfg->out_dir, name, ".in", it.input.d, it.input.n);
        if (g.facts.exit_code != 0) {
            char buf[16];
            int n = snprintf(buf, sizeof buf, "%d\n", g.facts.exit_code);
            write_or_die(cfg->out_dir, name, ".exit", buf, (size_t)n);
        }
        {
            const Facts *f = &g.facts;
            out_printf(manifest, "%s\t%s\t%d\t%d\t%d\t%d\t", name, cfg->t1 ? "t1" : cfg->ext ? "ext" : "default",
                       f->reads, f->exit_code, f->wide_literal, f->int_min);
            out_printf(manifest, "%s%s%s%s%s%s%s%s%s%s%s-\n", f->planned_panic ? "planned-panic," : "",
                       f->recursion ? "recursion," : "", f->paren_call ? "paren-call," : "",
                       f->bare_decl ? "bare-decl," : "", f->bare_read ? "bare-read," : "",
                       f->upper_names ? "phrase-word-names," : "", f->c_names ? "c-names," : "",
                       f->shadow_names ? "var-named-like-method," : "", f->crlf ? "crlf," : "",
                       f->no_final_eol ? "no-final-eol," : "", f->reads > 1 ? "multi-read," : "");
        }
        out_free(&src);
        out_free(&it.out);
        out_free(&it.input);
        pool_release(&g.pool);
        free(p);
        return;
    }
    die("program %u: no valid program after 1000 attempts", index);
}

static void usage(FILE *f) {
    fputs("usage: gen_legacy --seed N --count K --out DIR [--start I] [--t1] [--ext] [--multi-read]\n"
          "                  [--prefix P] [--quiet]\n"
          "Writes K random legacy ArnoldC programs with .out/.in/.exit sidecars and MANIFEST.tsv.\n",
          f);
}

static bool parse_u64(const char *s, uint64_t *out) {
    char *end;
    unsigned long long v;
    errno = 0;
    if (!s || !*s || *s == '-') return false;
    v = strtoull(s, &end, 0);
    if (errno || *end) return false;
    *out = (uint64_t)v;
    return true;
}

int main(int argc, char **argv) {
    Config cfg;
    Out manifest = {0};
    uint64_t v;
    unsigned i;
    int a;
    bool have_seed = false, have_count = false;
    char path[4096];

    memset(&cfg, 0, sizeof cfg);
    cfg.prefix = "p";
    for (a = 1; a < argc; a++) {
        const char *arg = argv[a];
        const char *val = a + 1 < argc ? argv[a + 1] : NULL;
        if (strcmp(arg, "--seed") == 0) {
            if (!parse_u64(val, &cfg.seed)) die("--seed needs a non-negative integer");
            have_seed = true;
            a++;
        } else if (strcmp(arg, "--count") == 0) {
            if (!parse_u64(val, &v) || v > 10000000) die("--count needs an integer <= 10000000");
            cfg.count = (unsigned)v;
            have_count = true;
            a++;
        } else if (strcmp(arg, "--start") == 0) {
            if (!parse_u64(val, &v) || v > 100000000) die("--start needs an integer");
            cfg.start = (unsigned)v;
            a++;
        } else if (strcmp(arg, "--out") == 0) {
            if (!val) die("--out needs a directory");
            cfg.out_dir = val;
            a++;
        } else if (strcmp(arg, "--prefix") == 0) {
            size_t k;
            if (!val || !*val) die("--prefix needs a value");
            for (k = 0; val[k]; k++)
                if (!((val[k] >= 'a' && val[k] <= 'z') || (val[k] >= 'A' && val[k] <= 'Z') ||
                      (k > 0 && ((val[k] >= '0' && val[k] <= '9') || val[k] == '_'))))
                    die("--prefix must be a Java class name prefix ([A-Za-z][A-Za-z0-9_]*)");
            cfg.prefix = val;
            a++;
        } else if (strcmp(arg, "--t1") == 0) {
            cfg.t1 = true;
        } else if (strcmp(arg, "--ext") == 0) {
            cfg.ext = true;
        } else if (strcmp(arg, "--multi-read") == 0) {
            cfg.multi_read = true;
        } else if (strcmp(arg, "--quiet") == 0) {
            cfg.quiet = true;
        } else if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            usage(stdout);
            return 0;
        } else {
            usage(stderr);
            die("unknown argument '%s'", arg);
        }
    }
    if (!have_seed || !have_count || !cfg.out_dir) {
        usage(stderr);
        return 2;
    }
    if (cfg.t1 && cfg.ext) die("--ext programs use default-dialect features; they cannot be combined with --t1");
    make_dirs(cfg.out_dir);

    out_puts(&manifest, "# gen_legacy MANIFEST: name\tmode\treads\texit\twide_literal\tint_min\tfeatures\n");
    out_printf(&manifest, "# --seed %" PRIu64 " --start %u --count %u%s%s%s\n", cfg.seed, cfg.start, cfg.count,
               cfg.t1 ? " --t1" : "", cfg.ext ? " --ext" : "", cfg.multi_read ? " --multi-read" : "");
    for (i = 0; i < cfg.count; i++) generate_one(&cfg, cfg.start + i, &manifest);
    if ((size_t)snprintf(path, sizeof path, "%s/MANIFEST.tsv", cfg.out_dir) >= sizeof path) die("path too long");
    if (!write_bytes(path, manifest.d, manifest.n)) die("cannot write %s: %s", path, strerror(errno));
    if (!cfg.quiet) printf("gen_legacy: wrote %u program%s to %s\n", cfg.count, cfg.count == 1 ? "" : "s", cfg.out_dir);
    out_free(&manifest);
    return 0;
}
