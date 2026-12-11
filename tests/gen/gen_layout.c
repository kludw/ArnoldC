/* gen_layout.c - differential layout generator for ArnoldC records
 * (REWRITE_PLAN §8 M5 exit "layout parity passes on arm64 and x86-64",
 * §4.7, sema/types.h "M5 LAYOUT CONTRACT", M5 decision (k)).
 *
 * Usage:
 *   gen_layout --seed S --count N --out DIR [--per-prog K] [--start I]
 *              [--arnoldc PATH] [--cc CC] [--x86 CLANG] [--jobs J]
 *              [--strict-c] [--timeout SECS] [--max-show M] [--quiet]
 *
 * N is the number of random top-level RECORD SHAPES (structs and unions);
 * they are batched K per program (default 50), so the default N = 500 is
 * ten programs. Program index i (0-based, from --start) depends only on
 * (seed, i, K): rerun one with `--start i --count K`.
 *
 * Shapes: structs and unions with 1-7 fields of every M5 field type - the
 * ten integer types, bool, f32, f64, pointers (to scalars, *const, *void,
 * to records declared earlier, later or the record itself, to opaque
 * records, pointers to pointers), slices (of scalars and of records),
 * str, fn types (records by value in their parameters, fn types returning
 * fn types), enums with every integer base type (and the default; any 6
 * consecutive programs have them all), [N]T arrays (nested, of
 * records, of fn types), records by value, typedef aliases - plus
 * anonymous struct and union members (nested up to 3 deep), @packed
 * records, @align(n) on records and on fields (inside and outside packed
 * records). Every field name is unique per record (f0, f1, ...), as the
 * flattened anonymous-member rule requires. The top-level declarations of
 * the ArnoldC program are written in a SHUFFLED order (declaration order
 * never matters); records refer to each other by pointer in any direction,
 * by value only "downwards", so there is never a by-value cycle.
 *
 * For each program the generator writes into DIR:
 *   lNNNNNN.arnoldc    the ArnoldC program: the declarations, then main
 *                      printing `PUMPING IRON(R) @align_of(R)` for every
 *                      record and `@offset_of(R, path)` for every field
 *                      reachable without a dot (anonymous members' fields
 *                      directly) and for one level of dotted paths through
 *                      nested by-value records (`f2.f0`); the size and
 *                      alignment of enums, arrays, fn types, slices, str
 *                      and aliases; and constants built from them in const
 *                      contexts (ICE TO SEE YOU, global and local array
 *                      lengths);
 *   lNNNNNN.oracle.c   the C ORACLE, written from the shapes directly (NOT
 *                      from arnoldc's output): every type a C typedef, every
 *                      record a C struct / union with C11 anonymous members,
 *                      __attribute__((packed, aligned(n))) on records,
 *                      _Alignas(n) on fields (__attribute__((aligned(n))) on
 *                      the fields of a packed record), printing sizeof /
 *                      _Alignof / offsetof for the same lines;
 *   lNNNNNN.exp.out    the same lines computed by this generator's own
 *                      model of the LAYOUT CONTRACT (a third, independent
 *                      model).
 * Each program is then checked by a worker process (at most J at a time):
 *   1. the oracle is compiled with `CC -std=c11 -O0 -w` and run; its output
 *      must equal the generator's model ("GENERATOR" bug otherwise: the
 *      model or the oracle is wrong, not arnoldc);
 *   2. with --arnoldc, the ArnoldC program is compiled (--keep-c; exit 0
 *      required) and run, and its stdout must equal the oracle's (the host
 *      check: arm64 here, x86-64 when the host is x86-64); with --strict-c
 *      the kept C must also pass `CC -std=c11 -Wall -Wextra -Wpedantic
 *      -Werror -O2 -fwrapv -fno-strict-aliasing -c` (the runner's rule);
 *   3. with --x86 CLANG (x86-64 parity proved at compile time, because x86
 *      binaries cannot run on an arm64 Mac): lNNNNNN.x86.c holds the
 *      oracle's type section (only <stdint.h>, <stddef.h>, <stdbool.h>)
 *      and one `_Static_assert(sizeof / _Alignof / offsetof(...) == V)` per
 *      value the ArnoldC program printed (or, without --arnoldc, per value
 *      of the model); it must compile with
 *        CLANG -target x86_64-linux-gnu     -std=c11 -fsyntax-only -Werror
 *        CLANG -target x86_64-apple-macos11 -std=c11 -fsyntax-only -Werror
 *      and so must arnoldc's own generated C (with --arnoldc), whose
 *      emit_types section asserts sizeof, _Alignof and every offsetof of
 *      each record (emit.h "M5").
 * WHY THE TWO TARGETS AGREE: arm64 (AAPCS64 / Apple arm64) and x86-64 (SysV
 * and Apple) are both LP64 with identical sizes and alignments for every
 * type ArnoldC records can hold: intN_t / uintN_t N/8 bytes aligned N/8,
 * bool 1, float 4, double 8 (aligned 8 on both: x86-64 SysV, unlike i386),
 * every pointer and function pointer 8, size_t / ptrdiff_t 8; long double
 * (16 on x86-64, 8 or 16 on arm64) is not in the language, and both use
 * the same C struct rules (gcc / clang `packed` and `aligned`). Step 3
 * proves it for every generated shape instead of assuming it.
 * The environment is passed through, so ARNOLDC_SANITIZE (the Makefile's
 * GEN_ENV) builds every ArnoldC program with sanitizers.
 * Exit status: 0 iff every program passed.
 *
 * Self-contained C11 + POSIX (fork / exec); no mutable globals.
 */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#endif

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

#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))

/* ------------------------------------------------------------------------ */
/* Utilities                                                                */
/* ------------------------------------------------------------------------ */

typedef struct Buf {
    char *d;
    size_t n, cap;
} Buf;

static void die(const char *fmt, ...) {
    va_list ap;
    fputs("gen_layout: ", stderr);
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

/* ------------------------------------------------------------------------ */
/* Random numbers (splitmix64)                                              */
/* ------------------------------------------------------------------------ */

typedef struct Rng {
    uint64_t s;
} Rng;

static uint64_t rng_next(Rng *r) {
    uint64_t z = (r->s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static uint32_t below(Rng *r, uint32_t n) { return n ? (uint32_t)(rng_next(r) % n) : 0; }
static bool pct(Rng *r, unsigned p) { return below(r, 100) < p; }

/* ------------------------------------------------------------------------ */
/* The shape model                                                          */
/* ------------------------------------------------------------------------ */

typedef enum TK {
    K_I8, K_I16, K_I32, K_I64, K_ISIZE, K_U8, K_U16, K_U32, K_U64, K_USIZE, /* the integer types */
    K_BOOL, K_F32, K_F64, K_VOID,
    K_PTR, K_SLICE, K_STR, K_FN, K_ENUM, K_ARRAY, K_REC, K_ALIAS, K_OPAQUE
} TK;
#define K_NINT 10

static const struct {
    const char *arn, *c;
    unsigned size;
} SCALAR[] = {
    {"i8", "int8_t", 1},     {"i16", "int16_t", 2},   {"i32", "int32_t", 4}, {"i64", "int64_t", 8},
    {"isize", "ptrdiff_t", 8}, {"u8", "uint8_t", 1},  {"u16", "uint16_t", 2}, {"u32", "uint32_t", 4},
    {"u64", "uint64_t", 8},  {"usize", "size_t", 8},  {"bool", "bool", 1},   {"f32", "float", 4},
    {"f64", "double", 8},    {"void", "void", 0},
};

struct Rec;

typedef struct Ty {
    TK k;
    unsigned id;              /* oracle typedef o_t<id> */
    const struct Ty *elem;    /* PTR / SLICE / ARRAY: element; ALIAS: target; FN: result */
    uint64_t n;               /* ARRAY: N */
    unsigned ref;             /* REC: record index; ENUM: enum index; ALIAS: alias index; OPAQUE: index */
    const struct Ty *params[3];
    unsigned np;              /* FN */
    bool ptr_const;           /* PTR: *const T */
    uint64_t size, align;     /* the model (LAYOUT CONTRACT) */
} Ty;

typedef struct Field {
    char name[16];
    const Ty *t;              /* NULL for an anonymous member */
    struct Rec *anon;         /* anonymous member */
    unsigned align_attr;      /* @align(n), 0: none */
    uint64_t off, palign;     /* the model: offset in the directly containing record, placement alignment */
} Field;

typedef struct Rec {
    unsigned idx;             /* R<idx> (top level); anonymous: unused */
    bool is_union, packed, anon, film_opener;
    unsigned align_attr;
    Field *f;
    unsigned nf;
    uint64_t size, align;
    const Ty *ty;             /* its K_REC Ty (top level) */
} Rec;

typedef struct EnumDef {
    TK base;
    bool explicit_base;       /* `: base` written (false only for i32: the default) */
    unsigned nm;
    int64_t vals[4];
    bool explicit_[4];
} EnumDef;

typedef struct Alias {
    const Ty *target;
    const Ty *ty;             /* the K_ALIAS Ty */
} Alias;

/* One printed line: its label, the ArnoldC expressions and the C
 * expressions (parallel), and the model's values. */
#define MAX_VALS 3
typedef struct Line {
    char *label;
    unsigned nv;
    char *arn[MAX_VALS];
    char *c[MAX_VALS];
    uint64_t v[MAX_VALS];
} Line;

/* Oracle items, in dependency order: a typedef or a record body. */
typedef struct Item {
    bool is_rec;
    const Ty *t;
    Rec *r;
} Item;

typedef struct Gen {
    Rng rng;
    unsigned nrec, nenum, nopaque;
    Rec *recs;                /* top-level records */
    bool *rec_union;          /* decided up front (pointers name later records) */
    EnumDef *enums;
    Alias *aliases;
    unsigned nalias, calias;
    Ty **tys;                 /* every Ty, for freeing */
    unsigned nty, cty;
    Item *items;
    unsigned nitems, citems;
    Line *lines;
    unsigned nlines, clines;
    Rec **anons;              /* every anonymous record, for freeing */
    unsigned nanon, canon;
    unsigned cur;             /* the record being generated */
    unsigned misc_budget;
} Gen;

static uint64_t round_up(uint64_t x, uint64_t a) { return (x + a - 1) / a * a; }
static uint64_t umax(uint64_t a, uint64_t b) { return a > b ? a : b; }

static void push_item(Gen *g, bool is_rec, const Ty *t, Rec *r) {
    if (g->nitems == g->citems) {
        g->citems = g->citems ? g->citems * 2 : 64;
        g->items = xrealloc(g->items, g->citems * sizeof *g->items);
    }
    g->items[g->nitems].is_rec = is_rec;
    g->items[g->nitems].t = t;
    g->items[g->nitems].r = r;
    g->nitems++;
}

static Ty *new_ty(Gen *g, TK k) {
    Ty *t = xcalloc(1, sizeof *t);
    t->k = k;
    t->id = g->nty;
    if (g->nty == g->cty) {
        g->cty = g->cty ? g->cty * 2 : 64;
        g->tys = xrealloc(g->tys, g->cty * sizeof *g->tys);
    }
    g->tys[g->nty++] = t;
    return t;
}

/* Finish a Ty: compute its model layout and add its oracle typedef. */
static const Ty *fin(Gen *g, Ty *t) {
    switch (t->k) {
    case K_PTR: case K_FN: t->size = t->align = 8; break;
    case K_SLICE: case K_STR: t->size = 16; t->align = 8; break;
    case K_ENUM: t->size = t->align = SCALAR[g->enums[t->ref].base].size; break;
    case K_ARRAY: t->size = t->n * t->elem->size; t->align = t->elem->align; break;
    case K_REC: t->size = g->recs[t->ref].size; t->align = g->recs[t->ref].align; break; /* 0 until laid out */
    case K_ALIAS: t->size = t->elem->size; t->align = t->elem->align; break;
    case K_OPAQUE: t->size = t->align = 0; break;
    default: t->size = t->align = SCALAR[t->k].size; break;
    }
    push_item(g, false, t, NULL);
    return t;
}

static const Ty *mk_scalar(Gen *g, TK k) { return fin(g, new_ty(g, k)); }

static const Ty *mk_ptr(Gen *g, const Ty *elem, bool c) {
    Ty *t = new_ty(g, K_PTR);
    t->elem = elem;
    t->ptr_const = c;
    return fin(g, t);
}

static const Ty *mk_rec_ty(Gen *g, unsigned idx) {
    Ty *t = new_ty(g, K_REC);
    t->ref = idx;
    return fin(g, t);
}

/* Spelling ------------------------------------------------------------------ */

static void arn_type(Gen *g, Buf *b, const Ty *t) {
    /* iterative over the element chain; fn parameter lists recurse, bounded
     * by the generator's depth limit */
    while (t) {
        switch (t->k) {
        case K_PTR: bputs(b, t->ptr_const ? "*const " : "*"); t = t->elem; continue;
        case K_SLICE: bputs(b, "[]"); t = t->elem; continue;
        case K_ARRAY: bprintf(b, "[%" PRIu64 "]", t->n); t = t->elem; continue;
        case K_STR: bputs(b, "str"); return;
        case K_FN: {
            unsigned i;
            bputs(b, "fn(");
            for (i = 0; i < t->np; i++) {
                if (i) bputs(b, ", ");
                arn_type(g, b, t->params[i]);
            }
            bputs(b, ") ");
            t = t->elem;
            continue;
        }
        case K_ENUM: bprintf(b, "E%u", t->ref); return;
        case K_REC: bprintf(b, "R%u", t->ref); return;
        case K_ALIAS: bprintf(b, "A%u", t->ref); return;
        case K_OPAQUE: bprintf(b, "H%u", t->ref); return;
        default: bputs(b, SCALAR[t->k].arn); return;
        }
    }
}

static char *arn_type_str(Gen *g, const Ty *t) {
    Buf b = {0};
    arn_type(g, &b, t);
    return b.d;
}

static const char *rec_kw(Gen *g, unsigned idx) { return g->rec_union[idx] ? "union" : "struct"; }

/* The oracle typedef of t (o_t<id>). */
static void c_typedef(Gen *g, Buf *b, const Ty *t) {
    unsigned i;
    switch (t->k) {
    case K_PTR:
        if (t->elem->k == K_VOID) bprintf(b, "typedef %svoid *o_t%u;\n", t->ptr_const ? "const " : "", t->id);
        else bprintf(b, "typedef %so_t%u *o_t%u;\n", t->ptr_const ? "const " : "", t->elem->id, t->id);
        break;
    case K_SLICE: bprintf(b, "typedef struct { o_t%u *ptr; size_t len; } o_t%u;\n", t->elem->id, t->id); break;
    case K_STR: bprintf(b, "typedef struct { const uint8_t *ptr; size_t len; } o_t%u;\n", t->id); break;
    case K_FN:
        if (t->elem->k == K_VOID) bprintf(b, "typedef void (*o_t%u)(", t->id);
        else bprintf(b, "typedef o_t%u (*o_t%u)(", t->elem->id, t->id);
        if (!t->np) bputs(b, "void");
        for (i = 0; i < t->np; i++) bprintf(b, "%so_t%u", i ? ", " : "", t->params[i]->id);
        bputs(b, ");\n");
        break;
    case K_ENUM: bprintf(b, "typedef %s o_t%u; /* E%u */\n", SCALAR[g->enums[t->ref].base].c, t->id, t->ref); break;
    case K_ARRAY: bprintf(b, "typedef o_t%u o_t%u[%" PRIu64 "];\n", t->elem->id, t->id, t->n); break;
    case K_REC: bprintf(b, "typedef %s R%u o_t%u;\n", rec_kw(g, t->ref), t->ref, t->id); break;
    case K_ALIAS: bprintf(b, "typedef o_t%u o_t%u; /* A%u */\n", t->elem->id, t->id, t->ref); break;
    case K_OPAQUE: bprintf(b, "typedef struct H%u o_t%u;\n", t->ref, t->id); break;
    case K_VOID: break; /* only a pointee or a result: spelled `void` there */
    default: bprintf(b, "typedef %s o_t%u;\n", SCALAR[t->k].c, t->id); break;
    }
}

/* Types ---------------------------------------------------------------------- */

#define MAX_TYPE_SIZE 512u
#define MAX_DEPTH 3

static const Ty *rnd_type(Gen *g, unsigned depth);

static const Ty *rnd_scalar(Gen *g) {
    unsigned r = below(&g->rng, 13);
    return mk_scalar(g, (TK)r); /* K_I8 .. K_F64 */
}

static const Ty *rnd_any_rec_ptr_target(Gen *g) {
    unsigned r = below(&g->rng, 100);
    if (r < 15 && g->nopaque) {
        Ty *t = new_ty(g, K_OPAQUE);
        t->ref = below(&g->rng, g->nopaque);
        return fin(g, t);
    }
    if (r < 30) return mk_rec_ty(g, g->cur); /* the record itself */
    return mk_rec_ty(g, below(&g->rng, g->nrec)); /* earlier, later or itself */
}

static const Ty *rnd_ptr(Gen *g, unsigned depth) {
    unsigned r = below(&g->rng, 100);
    if (r < 30) return mk_ptr(g, rnd_scalar(g), pct(&g->rng, 30));
    if (r < 65) return mk_ptr(g, rnd_any_rec_ptr_target(g), pct(&g->rng, 15));
    if (r < 75) return mk_ptr(g, mk_scalar(g, K_VOID), pct(&g->rng, 30));
    if (r < 85 && depth < MAX_DEPTH) return mk_ptr(g, rnd_ptr(g, depth + 1), false);
    if (depth < MAX_DEPTH) return mk_ptr(g, rnd_type(g, depth + 1), false);
    return mk_ptr(g, rnd_scalar(g), false);
}

static const Ty *rnd_fn(Gen *g, unsigned depth) {
    Ty *t = new_ty(g, K_FN);
    unsigned i;
    t->np = below(&g->rng, 4);
    for (i = 0; i < t->np; i++) {
        unsigned r = below(&g->rng, 100);
        if (r < 20) t->params[i] = mk_rec_ty(g, below(&g->rng, g->nrec)); /* by value, maybe incomplete */
        else if (r < 30 && depth < MAX_DEPTH) t->params[i] = rnd_fn(g, depth + 1);
        else if (r < 45) t->params[i] = rnd_ptr(g, MAX_DEPTH);
        else t->params[i] = rnd_scalar(g);
    }
    {
        unsigned r = below(&g->rng, 100);
        if (r < 35) t->elem = mk_scalar(g, K_VOID);
        else if (r < 45 && depth < MAX_DEPTH) t->elem = rnd_fn(g, depth + 1); /* fn returning fn */
        else if (r < 55) t->elem = mk_rec_ty(g, below(&g->rng, g->nrec));
        else if (r < 65) t->elem = mk_scalar(g, K_STR);
        else t->elem = rnd_scalar(g);
    }
    return fin(g, t);
}

static const Ty *rnd_type(Gen *g, unsigned depth) {
    for (;;) {
        unsigned r = below(&g->rng, 100);
        if (r < 28) return mk_scalar(g, (TK)below(&g->rng, K_NINT));
        if (r < 32) return mk_scalar(g, K_BOOL);
        if (r < 35) return mk_scalar(g, K_F32);
        if (r < 38) return mk_scalar(g, K_F64);
        if (r < 50) return rnd_ptr(g, depth);
        if (r < 55) {
            Ty *t = new_ty(g, K_SLICE);
            unsigned q = below(&g->rng, 3);
            t->elem = q == 0 ? rnd_scalar(g) : q == 1 ? mk_rec_ty(g, below(&g->rng, g->nrec)) : rnd_ptr(g, MAX_DEPTH);
            return fin(g, t);
        }
        if (r < 59) return mk_scalar(g, K_STR);
        if (r < 65) return rnd_fn(g, depth);
        if (r < 71 && g->nenum) {
            Ty *t = new_ty(g, K_ENUM);
            t->ref = below(&g->rng, g->nenum);
            return fin(g, t);
        }
        if (r < 83 && depth < MAX_DEPTH) {
            const Ty *e = rnd_type(g, depth + 1);
            uint64_t n = pct(&g->rng, 85) ? 1 + below(&g->rng, 5) : (uint64_t[]){7, 13, 16, 31}[below(&g->rng, 4)];
            Ty *t;
            if (e->size == 0 || e->size * n > MAX_TYPE_SIZE) continue;
            t = new_ty(g, K_ARRAY);
            t->elem = e;
            t->n = n;
            return fin(g, t);
        }
        if (r < 95 && g->cur > 0) {
            unsigned j = below(&g->rng, g->cur);
            if (g->recs[j].size > MAX_TYPE_SIZE) continue;
            return mk_rec_ty(g, j); /* by value: an earlier, complete record */
        }
        if (r >= 95 && depth < MAX_DEPTH) {
            const Ty *target = rnd_type(g, depth + 1);
            Ty *t;
            if (g->nalias == g->calias) {
                g->calias = g->calias ? g->calias * 2 : 16;
                g->aliases = xrealloc(g->aliases, g->calias * sizeof *g->aliases);
            }
            t = new_ty(g, K_ALIAS);
            t->elem = target;
            t->ref = g->nalias;
            g->aliases[g->nalias].target = target;
            g->aliases[g->nalias].ty = t;
            g->nalias++;
            return fin(g, t);
        }
    }
}

/* Records ---------------------------------------------------------------------- */

static unsigned rnd_pow2(Gen *g, unsigned lo, unsigned hi) {
    unsigned n = lo;
    unsigned steps = 0, k;
    while ((n << steps) < hi) steps++;
    k = below(&g->rng, steps + 1);
    return n << k;
}

/* Lay out r per the LAYOUT CONTRACT (anonymous members first: nesting is
 * bounded by MAX_DEPTH). */
static void layout(Rec *r, bool packed) {
    uint64_t off = 0, size = 0, al = 1;
    unsigned i;
    for (i = 0; i < r->nf; i++) {
        Field *f = &r->f[i];
        uint64_t fs, fa;
        if (f->anon) {
            layout(f->anon, false); /* never packed (C) */
            fs = f->anon->size;
            fa = f->anon->align;
        } else {
            fs = f->t->size;
            fa = f->t->align;
        }
        if (packed) f->palign = f->align_attr ? f->align_attr : 1;
        else f->palign = umax(fa, f->align_attr);
        al = umax(al, f->palign);
        if (r->is_union) {
            f->off = 0;
            size = umax(size, fs);
        } else {
            off = round_up(off, f->palign);
            f->off = off;
            off += fs;
            size = off;
        }
    }
    r->align = umax(al, r->align_attr);
    r->size = round_up(size, r->align);
}

static void gen_fields(Gen *g, Rec *r, unsigned *counter, unsigned anon_depth, bool in_packed) {
    unsigned i, n = r->is_union ? 1 + below(&g->rng, 4) : 1 + below(&g->rng, 7);
    r->f = xcalloc(n, sizeof *r->f);
    r->nf = n;
    for (i = 0; i < n; i++) {
        Field *f = &r->f[i];
        if (anon_depth < MAX_DEPTH && pct(&g->rng, 12)) {
            Rec *a = xcalloc(1, sizeof *a);
            a->anon = true;
            a->is_union = pct(&g->rng, 50);
            a->film_opener = pct(&g->rng, 20);
            if (g->nanon == g->canon) {
                g->canon = g->canon ? g->canon * 2 : 16;
                g->anons = xrealloc(g->anons, g->canon * sizeof *g->anons);
            }
            g->anons[g->nanon++] = a;
            gen_fields(g, a, counter, anon_depth + 1, false);
            f->anon = a;
            continue;
        }
        snprintf(f->name, sizeof f->name, "f%u", (*counter)++);
        f->t = rnd_type(g, 0);
        if (pct(&g->rng, 10)) {
            if (in_packed) f->align_attr = rnd_pow2(g, 1, 32);
            else f->align_attr = rnd_pow2(g, (unsigned)f->t->align, (unsigned)f->t->align * 8);
        }
    }
}

static void gen_record(Gen *g, unsigned idx) {
    Rec *r = &g->recs[idx];
    unsigned counter = 0;
    g->cur = idx;
    r->idx = idx;
    r->is_union = g->rec_union[idx];
    r->packed = pct(&g->rng, 15);
    r->film_opener = pct(&g->rng, 15);
    gen_fields(g, r, &counter, 0, r->packed);
    r->align_attr = 0;
    layout(r, r->packed);
    if (pct(&g->rng, 10)) {
        r->align_attr = r->packed ? rnd_pow2(g, 1, 64) : rnd_pow2(g, (unsigned)r->align, (unsigned)r->align * 8);
        layout(r, r->packed);
    }
    push_item(g, true, NULL, r);
}

/* Printed lines ------------------------------------------------------------------- */

static Line *new_line(Gen *g, const char *label) {
    Line *l;
    if (g->nlines == g->clines) {
        g->clines = g->clines ? g->clines * 2 : 128;
        g->lines = xrealloc(g->lines, g->clines * sizeof *g->lines);
    }
    l = &g->lines[g->nlines++];
    memset(l, 0, sizeof *l);
    l->label = xstrdup(label);
    return l;
}

static void line_val(Line *l, char *arn, char *c, uint64_t v) {
    if (l->nv >= MAX_VALS) die("internal: too many values on a line");
    l->arn[l->nv] = arn;
    l->c[l->nv] = c;
    l->v[l->nv] = v;
    l->nv++;
}

static const Ty *unalias(const Ty *t) {
    while (t->k == K_ALIAS) t = t->elem;
    return t;
}

/* Every offset line of record r (top-level index idx): fields reachable
 * without a dot (anonymous members flattened), plus one level of dotted
 * paths through named by-value record fields. */
static void offset_lines(Gen *g, unsigned idx, const Rec *r, const char *prefix, uint64_t base, unsigned dotted) {
    unsigned i;
    for (i = 0; i < r->nf; i++) {
        const Field *f = &r->f[i];
        if (f->anon) {
            offset_lines(g, idx, f->anon, prefix, base + f->off, dotted);
            continue;
        }
        {
            char path[128], label[160], sub[136];
            Line *l;
            const Ty *u = unalias(f->t);
            snprintf(path, sizeof path, "%s%s", prefix, f->name);
            snprintf(label, sizeof label, "R%u.%s", idx, path);
            l = new_line(g, label);
            line_val(l, pathf("@offset_of(R%u, %s)", idx, path), pathf("offsetof(%s R%u, %s)", rec_kw(g, idx), idx, path),
                     base + f->off);
            if (u->k == K_REC && dotted == 0) {
                snprintf(sub, sizeof sub, "%s.", path);
                offset_lines(g, idx, &g->recs[u->ref], sub, base + f->off, dotted + 1);
            }
        }
    }
}

static void type_line(Gen *g, const Ty *t) {
    char label[32];
    Line *l;
    char *s = arn_type_str(g, t);
    snprintf(label, sizeof label, "t%u", t->id);
    l = new_line(g, label);
    line_val(l, pathf("PUMPING IRON(%s)", s), pathf("sizeof(o_t%u)", t->id), t->size);
    line_val(l, pathf("@align_of(%s)", s), pathf("_Alignof(o_t%u)", t->id), t->align);
    free(s);
}

/* ------------------------------------------------------------------------ */
/* Program generation                                                       */
/* ------------------------------------------------------------------------ */

typedef struct Program {
    Buf arn, oracle, x86head, exp;
    Gen g;
} Program;

static void gen_free(Gen *g) {
    unsigned i, j;
    for (i = 0; i < g->nty; i++) free(g->tys[i]);
    free(g->tys);
    for (i = 0; i < g->nrec; i++) free(g->recs[i].f);
    for (i = 0; i < g->nanon; i++) {
        free(g->anons[i]->f);
        free(g->anons[i]);
    }
    free(g->anons);
    free(g->recs);
    free(g->rec_union);
    free(g->enums);
    free(g->aliases);
    free(g->items);
    for (i = 0; i < g->nlines; i++) {
        free(g->lines[i].label);
        for (j = 0; j < g->lines[i].nv; j++) {
            free(g->lines[i].arn[j]);
            free(g->lines[i].c[j]);
        }
    }
    free(g->lines);
}

static void arn_fields(Gen *g, Buf *b, const Rec *r, unsigned indent) {
    unsigned i;
    for (i = 0; i < r->nf; i++) {
        const Field *f = &r->f[i];
        if (f->anon) {
            const Rec *a = f->anon;
            bprintf(b, "%*s%s\n", (int)indent, "",
                    a->is_union ? "WE'RE TWINS" : a->film_opener ? "I'M CYBERNETIC ORGANISM" : "I'M A CYBERNETIC ORGANISM");
            arn_fields(g, b, a, indent + 4);
            bprintf(b, "%*s%s\n", (int)indent, "", a->is_union ? "SEPARATED AT BIRTH" : "LIVING TISSUE OVER A METAL ENDOSKELETON");
            continue;
        }
        if (f->align_attr) bprintf(b, "%*s@align(%u)\n", (int)indent, "", f->align_attr);
        bprintf(b, "%*sHEY CHRISTMAS TREE %s: ", (int)indent, "", f->name);
        arn_type(g, b, f->t);
        bputs(b, "\n");
    }
}

static void c_fields(Buf *b, const Rec *r, unsigned indent, bool packed) {
    unsigned i;
    for (i = 0; i < r->nf; i++) {
        const Field *f = &r->f[i];
        if (f->anon) {
            bprintf(b, "%*s%s {\n", (int)indent, "", f->anon->is_union ? "union" : "struct");
            c_fields(b, f->anon, indent + 4, false);
            bprintf(b, "%*s};\n", (int)indent, "");
            continue;
        }
        if (f->align_attr && packed)
            bprintf(b, "%*so_t%u %s __attribute__((aligned(%u)));\n", (int)indent, "", f->t->id, f->name, f->align_attr);
        else if (f->align_attr)
            bprintf(b, "%*s_Alignas(%u) o_t%u %s;\n", (int)indent, "", f->align_attr, f->t->id, f->name);
        else
            bprintf(b, "%*so_t%u %s;\n", (int)indent, "", f->t->id, f->name);
    }
}

static void shuffle(Rng *rng, unsigned *a, unsigned n) {
    unsigned i;
    for (i = n; i > 1; i--) {
        unsigned j = below(rng, i), t = a[i - 1];
        a[i - 1] = a[j];
        a[j] = t;
    }
}

/* Top-level declaration kinds for the shuffled ArnoldC order. */
enum { D_REC, D_ENUM, D_ALIAS, D_OPAQUE, D_CONST, D_GLOBAL, D_MAIN };

static void generate(Program *p, uint64_t seed, unsigned index, unsigned per_prog) {
    Gen *g = &p->g;
    unsigned i, j, nconst;
    unsigned *order, norder = 0;
    Buf mainb = {0};
    Buf constb = {0};
    memset(p, 0, sizeof *p);
    g->rng.s = seed * 0x9E3779B97F4A7C15ull + index * 0xD1B54A32D192ED03ull + 0x5eed;
    (void)rng_next(&g->rng);
    g->nrec = per_prog;
    g->recs = xcalloc(g->nrec, sizeof *g->recs);
    g->rec_union = xcalloc(g->nrec, sizeof *g->rec_union);
    for (i = 0; i < g->nrec; i++) g->rec_union[i] = pct(&g->rng, 25);
    g->nopaque = below(&g->rng, 3);
    /* The first two enums of every program rotate through the 11 base
     * variants (the ten integer types written out, then the default i32
     * with no `: base`), so any 6 consecutive programs - the default N=500
     * is ten - cover every base type whatever the seed; the rest are
     * random. */
    g->nenum = 2 + below(&g->rng, 3);
    g->enums = xcalloc(g->nenum, sizeof *g->enums);
    for (i = 0; i < g->nenum; i++) {
        EnumDef *e = &g->enums[i];
        int64_t next = 0;
        if (i < 2) {
            unsigned rot = (unsigned)((seed % (K_NINT + 1u) + 2u * (uint64_t)index + i) % (K_NINT + 1u));
            e->base = rot == K_NINT ? K_I32 : (TK)rot;
            e->explicit_base = rot != K_NINT;
        } else {
            e->base = (TK)below(&g->rng, K_NINT);
            e->explicit_base = e->base != K_I32 || pct(&g->rng, 30);
        }
        e->nm = 1 + below(&g->rng, 4);
        for (j = 0; j < e->nm; j++) {
            if (pct(&g->rng, 40)) {
                bool sig = e->base <= K_ISIZE;
                e->explicit_[j] = true;
                e->vals[j] = sig ? (int64_t)below(&g->rng, 200) - 100 : (int64_t)below(&g->rng, 120);
            } else {
                e->vals[j] = next;
            }
            next = e->vals[j] + 1;
        }
    }

    /* the records, in by-value dependency order */
    for (i = 0; i < g->nrec; i++) gen_record(g, i);

    /* ---- printed lines ---- */
    for (i = 0; i < g->nrec; i++) {
        char label[32];
        Line *l;
        snprintf(label, sizeof label, "R%u", i);
        l = new_line(g, label);
        line_val(l, pathf("PUMPING IRON(R%u)", i), pathf("sizeof(%s R%u)", rec_kw(g, i), i), g->recs[i].size);
        line_val(l, pathf("@align_of(R%u)", i), pathf("_Alignof(%s R%u)", rec_kw(g, i), i), g->recs[i].align);
        offset_lines(g, i, &g->recs[i], "", 0, 0);
    }
    for (i = 0; i < g->nenum; i++) {
        char label[32];
        Line *l;
        unsigned sz = SCALAR[g->enums[i].base].size;
        snprintf(label, sizeof label, "E%u", i);
        l = new_line(g, label);
        line_val(l, pathf("PUMPING IRON(E%u)", i), pathf("sizeof(%s)", SCALAR[g->enums[i].base].c), sz);
        line_val(l, pathf("@align_of(E%u)", i), pathf("_Alignof(%s)", SCALAR[g->enums[i].base].c), sz);
    }
    {
        /* a sample of the structural types (and aliases) */
        unsigned budget = 24, nty = g->nty;
        for (i = 0; i < nty && budget; i++) {
            const Ty *t = g->tys[i];
            if (t->k == K_ARRAY || t->k == K_FN || t->k == K_SLICE || t->k == K_ALIAS ||
                (t->k == K_STR && budget > 20)) {
                if (t->size == 0) continue;
                if (pct(&g->rng, 40)) continue;
                type_line(g, t);
                budget--;
            }
        }
    }

    /* ---- const contexts: ICE TO SEE YOU, global and local array lengths ---- */
    nconst = 2;
    for (i = 0; i < nconst; i++) {
        unsigned r = below(&g->rng, g->nrec);
        const Rec *rec = &g->recs[r];
        const Field *f = NULL;
        uint64_t v;
        char label[32];
        Line *l;
        for (j = 0; j < rec->nf; j++)
            if (!rec->f[j].anon) {
                f = &rec->f[j];
                break;
            }
        v = rec->size + rec->align + (f ? f->off : 0);
        bprintf(&constb, "ICE TO SEE YOU K%u: usize YOU SET US UP PUMPING IRON(R%u) + @align_of(R%u)", i, r, r);
        if (f) bprintf(&constb, " + @offset_of(R%u, %s)", r, f->name);
        bputs(&constb, "\n");
        bprintf(&constb, "HEY CHRISTMAS TREE g%u: [K%u + 1]u8\n", i, i);
        snprintf(label, sizeof label, "K%u", i);
        l = new_line(g, label);
        line_val(l, pathf("K%u", i),
                 f ? pathf("(sizeof(%s R%u) + _Alignof(%s R%u) + offsetof(%s R%u, %s))", rec_kw(g, r), r, rec_kw(g, r), r,
                           rec_kw(g, r), r, f->name)
                   : pathf("(sizeof(%s R%u) + _Alignof(%s R%u))", rec_kw(g, r), r, rec_kw(g, r), r),
                 v);
        line_val(l, pathf("g%u.len", i),
                 f ? pathf("(sizeof(%s R%u) + _Alignof(%s R%u) + offsetof(%s R%u, %s) + 1)", rec_kw(g, r), r, rec_kw(g, r), r,
                           rec_kw(g, r), r, f->name)
                   : pathf("(sizeof(%s R%u) + _Alignof(%s R%u) + 1)", rec_kw(g, r), r, rec_kw(g, r), r),
                 v + 1);
    }
    {
        unsigned r = below(&g->rng, g->nrec);
        Line *l = new_line(g, "local");
        bprintf(&mainb, "    HEY CHRISTMAS TREE loc: [@align_of(R%u) + PUMPING IRON(R%u)]u8\n", r, r);
        line_val(l, xstrdup("loc.len"), pathf("(_Alignof(%s R%u) + sizeof(%s R%u))", rec_kw(g, r), r, rec_kw(g, r), r),
                 g->recs[r].align + g->recs[r].size);
    }

    /* ---- the ArnoldC program ---- */
    bprintf(&p->arn, "// Generated by tests/gen/gen_layout.c (seed %" PRIu64 ", program %u, %u records): "
                     "PUMPING IRON / @align_of / @offset_of\n// against C sizeof / _Alignof / offsetof (M5 decision (k)).\n",
            seed, index, per_prog);
    bputs(&mainb, "");
    for (i = 0; i < g->nlines; i++) {
        const Line *l = &g->lines[i];
        bprintf(&mainb, "    TALK TO THE HAND \"%s\"", l->label);
        for (j = 0; j < l->nv; j++) bprintf(&mainb, ", \" \", %s", l->arn[j]);
        bputs(&mainb, "\n");
    }
    /* declaration order: shuffled */
    order = xmalloc((g->nrec + g->nenum + g->nalias + g->nopaque + 3) * 2 * sizeof *order);
    for (i = 0; i < g->nrec; i++) order[norder++] = D_REC << 16 | i;
    for (i = 0; i < g->nenum; i++) order[norder++] = D_ENUM << 16 | i;
    for (i = 0; i < g->nalias; i++) order[norder++] = D_ALIAS << 16 | i;
    for (i = 0; i < g->nopaque; i++) order[norder++] = D_OPAQUE << 16 | i;
    order[norder++] = D_CONST << 16;
    order[norder++] = D_MAIN << 16;
    shuffle(&g->rng, order, norder);
    for (i = 0; i < norder; i++) {
        unsigned kind = order[i] >> 16, k = order[i] & 0xffff;
        bputs(&p->arn, "\n");
        switch (kind) {
        case D_REC: {
            const Rec *r = &g->recs[k];
            bool packed_first = pct(&g->rng, 50);
            if (r->packed && packed_first) bputs(&p->arn, "@packed\n");
            if (r->align_attr) bprintf(&p->arn, "@align(%u)\n", r->align_attr);
            if (r->packed && !packed_first) bputs(&p->arn, "@packed\n");
            bprintf(&p->arn, "%s R%u\n",
                    r->is_union ? "WE'RE TWINS" : r->film_opener ? "I'M CYBERNETIC ORGANISM" : "I'M A CYBERNETIC ORGANISM", k);
            arn_fields(g, &p->arn, r, 4);
            bputs(&p->arn, r->is_union ? "SEPARATED AT BIRTH\n" : "LIVING TISSUE OVER A METAL ENDOSKELETON\n");
            break;
        }
        case D_ENUM: {
            const EnumDef *e = &g->enums[k];
            bprintf(&p->arn, "CRUSH YOUR ENEMIES E%u", k);
            if (e->explicit_base) bprintf(&p->arn, ": %s", SCALAR[e->base].arn);
            bputs(&p->arn, "\n");
            for (j = 0; j < e->nm; j++) {
                bprintf(&p->arn, "    M%u", j);
                if (e->explicit_[j]) bprintf(&p->arn, " YOU SET US UP %" PRId64, e->vals[j]);
                bputs(&p->arn, "\n");
            }
            bputs(&p->arn, "HEAR THE LAMENTATION OF THEIR WOMEN\n");
            break;
        }
        case D_ALIAS: {
            char *s = arn_type_str(g, g->aliases[k].target);
            bprintf(&p->arn, "IF I'M NOT ME THEN WHO THE HELL AM I A%u: %s\n", k, s);
            free(s);
            break;
        }
        case D_OPAQUE:
            bprintf(&p->arn, "I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM H%u\n", k);
            break;
        case D_CONST: bputs(&p->arn, constb.d ? constb.d : ""); break;
        case D_MAIN:
            bputs(&p->arn, "IT'S SHOWTIME\n");
            bputs(&p->arn, mainb.d ? mainb.d : "");
            bputs(&p->arn, "YOU HAVE BEEN TERMINATED\n");
            break;
        }
    }
    free(order);
    bfree(&mainb);
    bfree(&constb);

    /* ---- the C oracle's type section (shared with the x86 file) ---- */
    bprintf(&p->x86head, "/* Generated by tests/gen/gen_layout.c (seed %" PRIu64 ", program %u): the C layout oracle. */\n",
            seed, index);
    bputs(&p->x86head, "#include <stdint.h>\n#include <stddef.h>\n#include <stdbool.h>\n\n");
    for (i = 0; i < g->nrec; i++) bprintf(&p->x86head, "%s R%u;\n", rec_kw(g, i), i);
    for (i = 0; i < g->nopaque; i++) bprintf(&p->x86head, "struct H%u;\n", i);
    bputs(&p->x86head, "\n");
    for (i = 0; i < g->nitems; i++) {
        const Item *it = &g->items[i];
        if (!it->is_rec) {
            c_typedef(g, &p->x86head, it->t);
            continue;
        }
        {
            const Rec *r = it->r;
            bprintf(&p->x86head, "%s ", r->is_union ? "union" : "struct");
            if (r->packed && r->align_attr) bprintf(&p->x86head, "__attribute__((packed, aligned(%u))) ", r->align_attr);
            else if (r->packed) bputs(&p->x86head, "__attribute__((packed)) ");
            else if (r->align_attr) bprintf(&p->x86head, "__attribute__((aligned(%u))) ", r->align_attr);
            bprintf(&p->x86head, "R%u {\n", r->idx);
            c_fields(&p->x86head, r, 4, r->packed);
            bputs(&p->x86head, "};\n");
        }
    }
    bputs(&p->oracle, "#include <stdio.h>\n");
    bput(&p->oracle, p->x86head.d, p->x86head.n);
    bputs(&p->oracle, "\nint main(void) {\n");
    for (i = 0; i < g->nlines; i++) {
        const Line *l = &g->lines[i];
        bprintf(&p->oracle, "    printf(\"%s", l->label);
        for (j = 0; j < l->nv; j++) bputs(&p->oracle, " %zu");
        bputs(&p->oracle, "\\n\"");
        for (j = 0; j < l->nv; j++) bprintf(&p->oracle, ", (size_t)%s", l->c[j]);
        bputs(&p->oracle, ");\n");
        bputs(&p->exp, l->label);
        for (j = 0; j < l->nv; j++) bprintf(&p->exp, " %" PRIu64, l->v[j]);
        bputs(&p->exp, "\n");
    }
    bputs(&p->oracle, "    return 0;\n}\n");
}

/* The x86 static-assert file: the type section plus one assertion per value
 * in `out` (lines in the order of g->lines). False when out does not have
 * the expected shape (reported as a mismatch earlier). */
static bool x86_file(const Program *p, const Buf *out, Buf *x) {
    const Gen *g = &p->g;
    const char *s = out->d ? out->d : "";
    unsigned i, j;
    bput(x, p->x86head.d, p->x86head.n);
    bputs(x, "\n/* the values the ArnoldC program printed (PUMPING IRON / @align_of / @offset_of) */\n");
    for (i = 0; i < g->nlines; i++) {
        const Line *l = &g->lines[i];
        size_t ll = strlen(l->label);
        if (strncmp(s, l->label, ll) != 0) return false;
        s += ll;
        for (j = 0; j < l->nv; j++) {
            char *end;
            unsigned long long v;
            if (*s != ' ') return false;
            v = strtoull(s + 1, &end, 10);
            if (end == s + 1) return false;
            s = end;
            bprintf(x, "_Static_assert(%s == %llu, \"%s #%u\");\n", l->c[j], v, l->label, j);
        }
        if (*s != '\n') return false;
        s++;
    }
    return true;
}

/* ------------------------------------------------------------------------ */
/* Harness                                                                  */
/* ------------------------------------------------------------------------ */

typedef struct Harness {
    uint64_t seed;
    unsigned per_prog, start, nprogs, jobs, max_show;
    const char *out_dir, *arnoldc, *x86;
    char **cc;
    size_t ncc;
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
        fprintf(stderr, "gen_layout: cannot execute %s: %s\n", argv[0], strerror(errno));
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

static void args_cc(const Harness *h, Argv *a) {
    size_t i;
    a->n = 0;
    for (i = 0; i < h->ncc; i++) arg(a, h->cc[i]);
}

static void add_head(Buf *rep, const char *title, const Buf *text, unsigned max_lines) {
    size_t i = 0;
    unsigned lines = 0;
    bprintf(rep, "  %s:\n", title);
    while (text->d && i < text->n && lines < max_lines) {
        size_t j = i;
        while (j < text->n && text->d[j] != '\n') j++;
        bputs(rep, "    | ");
        bput(rep, text->d + i, j - i);
        bputs(rep, "\n");
        lines++;
        i = j + 1;
    }
    if (text->d && i < text->n) bputs(rep, "    | ...\n");
}

/* The record declaration of the line's record in the ArnoldC text or the
 * C oracle (for a mismatch report): from the line containing `needle` up to
 * the first line that starts (column 0) with one of the two closers. */
static bool add_decl(Buf *rep, const char *title, const Buf *text, const char *needle, const char *stop1,
                     const char *stop2) {
    const char *s = text->d ? strstr(text->d, needle) : NULL;
    unsigned lines = 0;
    if (!s) return false;
    while (s > text->d && s[-1] != '\n') s--;
    bprintf(rep, "  %s:\n", title);
    while (*s && lines < 40) {
        const char *e = strchr(s, '\n');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        bputs(rep, "    | ");
        bput(rep, s, n);
        bputs(rep, "\n");
        lines++;
        if (lines > 1 && (!strncmp(s, stop1, strlen(stop1)) || !strncmp(s, stop2, strlen(stop2)))) break;
        if (!e) break;
        s = e + 1;
    }
    return true;
}

/* Compare line by line; on a mismatch report the first differing line and
 * the declarations of its record. */
static bool compare(Buf *rep, const char *what, const Buf *want, const Buf *got, const Buf *arn, const Buf *oracle) {
    const char *a = want->d ? want->d : "", *b = got->d ? got->d : "";
    unsigned line = 1;
    if (want->n == got->n && memcmp(a, b, want->n) == 0) return true;
    while (*a && *b) {
        const char *ea = strchr(a, '\n'), *eb = strchr(b, '\n');
        size_t na = ea ? (size_t)(ea - a) : strlen(a), nb = eb ? (size_t)(eb - b) : strlen(b);
        if (na != nb || memcmp(a, b, na) != 0) break;
        if (!ea || !eb) break;
        a = ea + 1;
        b = eb + 1;
        line++;
    }
    {
        const char *ea = strchr(a, '\n'), *eb = strchr(b, '\n');
        int na = (int)(ea ? (size_t)(ea - a) : strlen(a)), nb = (int)(eb ? (size_t)(eb - b) : strlen(b));
        char rec[32] = {0}, needle[48], cneedle[48];
        size_t k = 0;
        bprintf(rep, "  %s differ at line %u:\n    expected: %.*s\n    actual:   %.*s\n", what, line, na, a, nb, b);
        while (k + 1 < sizeof rec && a[k] && a[k] != ' ' && a[k] != '.' && a[k] != '\n') {
            rec[k] = a[k];
            k++;
        }
        if (rec[0] == 'R') {
            snprintf(needle, sizeof needle, "ORGANISM %s\n", rec);
            if (!add_decl(rep, "ArnoldC declaration", arn, needle, "LIVING TISSUE", "SEPARATED AT BIRTH")) {
                snprintf(needle, sizeof needle, "TWINS %s\n", rec);
                add_decl(rep, "ArnoldC declaration", arn, needle, "LIVING TISSUE", "SEPARATED AT BIRTH");
            }
            snprintf(cneedle, sizeof cneedle, " %s {\n", rec);
            add_decl(rep, "C oracle declaration", oracle, cneedle, "};", "};");
        }
    }
    return false;
}

enum { R_PASS = 0, R_FAIL = 1, R_GEN = 3 };

static int run_one(const Harness *h, unsigned index) {
    Program p;
    Buf rep = {0}, oout = {0}, pout = {0}, perr = {0}, x = {0};
    char *base = pathf("%s/l%06u", h->out_dir, index);
    char *f_arn = pathf("%s.arnoldc", base), *f_c = pathf("%s.oracle.c", base), *f_exp = pathf("%s.exp.out", base),
         *f_or = pathf("%s.oracle", base), *f_oo = pathf("%s.oracle.out", base), *f_oe = pathf("%s.oracle.err", base),
         *f_pr = pathf("%s.prog", base), *f_pc = pathf("%s.prog.c", base), *f_po = pathf("%s.prog.out", base),
         *f_pe = pathf("%s.prog.err", base), *f_co = pathf("%s.compile.out", base), *f_ce = pathf("%s.compile.err", base),
         *f_x = pathf("%s.x86.c", base), *f_so = pathf("%s.strict.o", base), *f_res = pathf("%s.result", base);
    Argv a = {0};
    Proc pr;
    int result = R_PASS;
    const Buf *values = NULL;

    generate(&p, h->seed, index, h->per_prog);
    if (!write_file(f_arn, &p.arn) || !write_file(f_c, &p.oracle) || !write_file(f_exp, &p.exp))
        die("cannot write %s.*: %s", base, strerror(errno));

    /* 1. the oracle against the model */
    args_cc(h, &a);
    arg(&a, "-std=c11");
    arg(&a, "-O0");
    arg(&a, "-w");
    arg(&a, "-o");
    arg(&a, f_or);
    arg(&a, f_c);
    pr = run_proc(a.v, f_co, f_ce, h->timeout * 6);
    if (!pr.ok || pr.status != 0) {
        Buf e = {0};
        read_file(f_ce, &e);
        bputs(&rep, "  the C oracle does not compile (generator bug)\n");
        add_head(&rep, "cc", &e, 15);
        bfree(&e);
        result = R_GEN;
        goto done;
    }
    a.n = 0;
    arg(&a, f_or);
    pr = run_proc(a.v, f_oo, f_oe, h->timeout);
    read_file(f_oo, &oout);
    if (!pr.ok || pr.status != 0) {
        bprintf(&rep, "  the C oracle failed (status %d, signal %d)\n", pr.status, pr.sig);
        result = R_GEN;
        goto done;
    }
    if (!compare(&rep, "the C oracle (expected) and the generator's layout model (actual)", &oout, &p.exp, &p.arn,
                 &p.oracle)) {
        result = R_GEN;
        goto done;
    }
    values = &p.exp;

    /* 2. arnoldc on the host */
    if (h->arnoldc) {
        a.n = 0;
        arg(&a, h->arnoldc);
        arg(&a, f_arn);
        arg(&a, "-o");
        arg(&a, f_pr);
        arg(&a, "--keep-c");
        arg(&a, "--plain");
        arg(&a, "--color=never");
        pr = run_proc(a.v, f_co, f_ce, h->timeout * 6);
        if (!pr.ok || pr.status != 0) {
            Buf e = {0};
            read_file(f_ce, &e);
            bprintf(&rep, "  arnoldc failed (status %d, signal %d%s)\n", pr.status, pr.sig, pr.timed_out ? ", timed out" : "");
            add_head(&rep, "arnoldc", &e, 30);
            bfree(&e);
            result = R_FAIL;
            goto done;
        }
        if (h->strict_c) {
            args_cc(h, &a);
            arg(&a, "-std=c11");
            arg(&a, "-Wall");
            arg(&a, "-Wextra");
            arg(&a, "-Wpedantic");
            arg(&a, "-Werror");
            arg(&a, "-O2");
            arg(&a, "-fwrapv");
            arg(&a, "-fno-strict-aliasing");
            arg(&a, "-c");
            arg(&a, "-o");
            arg(&a, f_so);
            arg(&a, f_pc);
            pr = run_proc(a.v, f_co, f_ce, h->timeout * 6);
            if (!pr.ok || pr.status != 0) {
                Buf e = {0};
                read_file(f_ce, &e);
                bputs(&rep, "  the generated C is not clean under -Wall -Wextra -Wpedantic -Werror -O2\n");
                add_head(&rep, "cc", &e, 20);
                bfree(&e);
                result = R_FAIL;
                goto done;
            }
        }
        a.n = 0;
        arg(&a, f_pr);
        pr = run_proc(a.v, f_po, f_pe, h->timeout);
        read_file(f_po, &pout);
        read_file(f_pe, &perr);
        if (!pr.ok || pr.status != 0 || perr.n) {
            bprintf(&rep, "  the ArnoldC program failed (status %d, signal %d%s)\n", pr.status, pr.sig,
                    pr.timed_out ? ", timed out" : "");
            add_head(&rep, "stderr", &perr, 15);
            result = R_FAIL;
            goto done;
        }
        if (!compare(&rep, "the C oracle (expected) and the ArnoldC program (actual)", &oout, &pout, &p.arn, &p.oracle)) {
            result = R_FAIL;
            goto done;
        }
        values = &pout;
    }

    /* 3. x86-64 at compile time */
    if (h->x86) {
        static const char *const targets[] = {"x86_64-linux-gnu", "x86_64-apple-macos11"};
        unsigned t, which;
        if (!x86_file(&p, values, &x)) {
            bputs(&rep, "  internal: the printed values do not have the expected shape\n");
            result = R_GEN;
            goto done;
        }
        if (!write_file(f_x, &x)) die("cannot write %s: %s", f_x, strerror(errno));
        for (which = 0; which < (h->arnoldc ? 2u : 1u); which++) {
            for (t = 0; t < COUNT_OF(targets); t++) {
                a.n = 0;
                arg(&a, h->x86);
                arg(&a, "-target");
                arg(&a, targets[t]);
                arg(&a, "-std=c11");
                arg(&a, "-fsyntax-only");
                arg(&a, "-Werror");
                if (which == 1) {
                    arg(&a, "-Wall");
                    arg(&a, "-Wextra");
                    arg(&a, "-Wpedantic");
                }
                arg(&a, which == 0 ? f_x : f_pc);
                pr = run_proc(a.v, f_co, f_ce, h->timeout * 6);
                if (!pr.ok || pr.status != 0) {
                    Buf e = {0};
                    read_file(f_ce, &e);
                    bprintf(&rep, "  x86-64 (%s): %s does not compile: %s\n", targets[t], which == 0 ? f_x : f_pc,
                            which == 0 ? "a layout the program printed differs on x86-64"
                                       : "arnoldc's generated C (its layout _Static_asserts) fails on x86-64");
                    add_head(&rep, "clang", &e, 20);
                    bfree(&e);
                    result = R_FAIL;
                    goto done;
                }
            }
        }
    }

done: {
        Buf res = {0};
        bprintf(&res, "%d %u\n", result, p.g.nlines);
        bput(&res, rep.d ? rep.d : "", rep.n);
        if (result != R_PASS) bprintf(&res, "  rerun: gen_layout --seed %" PRIu64 " --start %u --count %u --per-prog %u --out DIR%s%s\n",
                                      h->seed, index, h->per_prog, h->per_prog, h->arnoldc ? " --arnoldc ARNOLDC" : "",
                                      h->x86 ? " --x86 CLANG" : "");
        write_file(f_res, &res);
        bfree(&res);
    }
    bfree(&rep);
    bfree(&oout);
    bfree(&pout);
    bfree(&perr);
    bfree(&x);
    bfree(&p.arn);
    bfree(&p.oracle);
    bfree(&p.x86head);
    bfree(&p.exp);
    gen_free(&p.g);
    free(a.v);
    free(base);
    free(f_arn); free(f_c); free(f_exp); free(f_or); free(f_oo); free(f_oe); free(f_pr); free(f_pc);
    free(f_po); free(f_pe); free(f_co); free(f_ce); free(f_x); free(f_so); free(f_res);
    return result;
}

static void usage(FILE *f) {
    fputs("usage: gen_layout --seed S --count N --out DIR [--per-prog K] [--start I]\n"
          "                  [--arnoldc PATH] [--cc CC] [--x86 CLANG] [--jobs J] [--strict-c]\n"
          "                  [--timeout SECS] [--max-show M] [--quiet]\n"
          "  N random record shapes, K per program (default 50); see the header of\n"
          "  tests/gen/gen_layout.c. Without --arnoldc only the generator's model is\n"
          "  checked against the C oracle (and, with --x86, the model's values on x86-64).\n",
          f);
}

int main(int argc, char **argv) {
    Harness h;
    unsigned long count = 500;
    const char *cc = "cc";
    unsigned *status;
    pid_t *pids;
    unsigned next, running = 0, done = 0, npass = 0, nfail = 0, ngen = 0, shown = 0;
    unsigned long lines = 0;
    time_t t0 = time(NULL);
    int i;
    memset(&h, 0, sizeof h);
    h.seed = 1;
    h.per_prog = 50;
    h.jobs = 8;
    h.timeout = 20;
    h.max_show = 5;
    for (i = 1; i < argc; i++) {
        const char *s = argv[i];
#define NEEDV()                                                   \
    do {                                                          \
        if (i + 1 >= argc) die("%s needs a value", s);            \
    } while (0)
        if (!strcmp(s, "--seed")) { NEEDV(); h.seed = strtoull(argv[++i], NULL, 10); }
        else if (!strcmp(s, "--count")) { NEEDV(); count = strtoul(argv[++i], NULL, 10); }
        else if (!strcmp(s, "--per-prog")) { NEEDV(); h.per_prog = (unsigned)strtoul(argv[++i], NULL, 10); }
        else if (!strcmp(s, "--start")) { NEEDV(); h.start = (unsigned)strtoul(argv[++i], NULL, 10); }
        else if (!strcmp(s, "--out")) { NEEDV(); h.out_dir = argv[++i]; }
        else if (!strcmp(s, "--arnoldc")) { NEEDV(); h.arnoldc = argv[++i]; }
        else if (!strcmp(s, "--cc")) { NEEDV(); cc = argv[++i]; }
        else if (!strcmp(s, "--x86")) { NEEDV(); h.x86 = argv[++i]; if (!*h.x86) h.x86 = NULL; }
        else if (!strcmp(s, "--jobs")) { NEEDV(); h.jobs = (unsigned)strtoul(argv[++i], NULL, 10); }
        else if (!strcmp(s, "--timeout")) { NEEDV(); h.timeout = (int)strtol(argv[++i], NULL, 10); }
        else if (!strcmp(s, "--max-show")) { NEEDV(); h.max_show = (unsigned)strtoul(argv[++i], NULL, 10); }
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
    if (h.per_prog == 0 || h.per_prog > 4000 || h.jobs == 0 || h.timeout <= 0)
        die("--per-prog (1..4000), --jobs and --timeout must be positive");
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
    status = xcalloc(h.nprogs, sizeof *status);
    pids = xcalloc(h.nprogs, sizeof *pids);
    if (!h.quiet)
        printf("gen-layout: %u programs x %u record shapes (seed %" PRIu64 ", %u jobs)%s%s\n", h.nprogs, h.per_prog, h.seed,
               h.jobs, h.arnoldc ? "" : " - model/oracle self-check only (no --arnoldc)",
               h.x86 ? ", x86-64 by static assertions" : "");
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
        char *res = pathf("%s/l%06u.result", h.out_dir, h.start + next);
        if (read_file(res, &r) && r.n) {
            const char *sp = strchr(r.d, ' ');
            if (sp) lines += strtoul(sp + 1, NULL, 10);
        }
        if (status[next] == R_PASS) {
            npass++;
        } else {
            if (status[next] == R_GEN) ngen++;
            else nfail++;
            if (shown < h.max_show) {
                const char *nl = r.d ? strchr(r.d, '\n') : NULL;
                printf("---- %s l%06u\n%s", status[next] == R_GEN ? "GENERATOR BUG" : status[next] == 99u ? "CRASH (worker)" : "FAIL",
                       h.start + next, nl ? nl + 1 : "(no report)\n");
                shown++;
            }
        }
        bfree(&r);
        free(res);
    }
    printf("gen-layout: %s: %u record shapes in %u programs (%lu layout lines, seed %" PRIu64 "): %u passed, %u failed%s, %ld s\n",
           (nfail || ngen) ? "FAIL" : "PASS", h.nprogs * h.per_prog, h.nprogs, lines, h.seed, npass, nfail + ngen,
           ngen ? " (including generator/oracle disagreements)" : "", (long)(time(NULL) - t0));
    if (!h.arnoldc) printf("gen-layout: no --arnoldc given: checked the generator's model against its C oracle only\n");
    free(status);
    free(pids);
    free(h.cc[0]);
    free(h.cc);
    return (nfail || ngen) ? 1 : 0;
}
