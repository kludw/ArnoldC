/* gen_abi.c - cross-language ABI generator for ArnoldC <-> C calls
 * (REWRITE_PLAN §8 M6 deliverable and exit "1,000 random ABI signatures all
 * pass on both platforms", §9 item 6 "gen_abi: cross-calls in both
 * directions", M6 decision (o)).
 *
 * Usage:
 *   gen_abi --seed S --count N --out DIR [--per-prog K] [--start I]
 *           [--arnoldc PATH] [--cc CC] [--x86 CLANG] [--jobs J] [--strict-c]
 *           [--timeout SECS] [--max-show M] [--quiet]
 *
 * N random SIGNATURES, batched K per program (default 50). Program index i
 * (0-based, from --start) depends only on (seed, i, K), so a failure is
 * rerun alone with `--start i --count K`. Each program is a directory
 * DIR/pNNNNNN/ holding:
 *   abi.arnoldc  the ArnoldC side, compiled with `arnoldc -c -o abi.o
 *                --emit-header=abi.h --keep-c` (a library: no IT'S
 *                SHOWTIME, so no C main);
 *   host.c       the C side: #include "abi.h", then the C callees and the C
 *                main, linked with `CC -std=c11 -Wall -Wextra -Wpedantic
 *                -Werror host.c abi.o <arnoldc --print-runtime> -lm`;
 *   expected.out the one line the program must print.
 *
 * SIGNATURES. Parameter lists of 0-12 values (so some go on the stack: the
 * Apple arm64 rules for packed stack arguments, AAPCS64 and SysV) of: the
 * fixed-width integers i8..u64, isize / usize, every c_* integer type
 * (c_char, c_long next to i64, c_size, c_ssize, ...), bool, f32, f64,
 * pointers (*u8, *const i32, *void, *const c_char, *Record), enums of
 * every fixed-width base, and records BY VALUE: small (<= 16 bytes) and
 * large integer records, HFAs (1-4 f32 or 1-4 f64, also through a nested
 * record), mixed float / integer records, records holding bools, chars,
 * pointers, enums and other records. Results: void, any scalar, pointer,
 * enum or record. Three kinds:
 *   FIXED     ArnoldC calls the C callee c_fix_G (an extern; its argument
 *             hash comes back through the C global abi_c_last, an extern
 *             VARIABLE on the ArnoldC side); C calls the ArnoldC callee
 *             f_G through its @export("arn_fix_G") header prototype; and C
 *             calls f_G again as a CALLBACK fn value that ArnoldC passes to
 *             c_cb_G.
 *   VARIADIC  1-3 fixed parameters (the last one of a type default
 *             promotion leaves unchanged), then 1-8 extra arguments of any
 *             scalar type: ArnoldC calls the C variadic c_var_G (default
 *             promotions made explicit by arnoldc), the ArnoldC variadic
 *             v_G (read with @va_arg of the promoted type and cast back)
 *             directly, and either through a VARIADIC FN VALUE; C calls v_G
 *             through @export("arn_var_G").
 *   VALIST    the ArnoldC variadic fwd_G(n: c_int, ...) reads the first k
 *             extra arguments with @va_arg, forwards the rest TWICE with
 *             @va_rest() to the C v-function c_vl_G(h: u64, ap: c_va_list),
 *             then reads the rest itself; called from ArnoldC and from C
 *             (@export("arn_fwd_G")).
 * CHECKSUMS IN BOTH DIRECTIONS. Every callee hashes the exact bits of each
 * argument it received (integers zero-extended from their own width, bool
 * 0/1, f32 / f64 their IEEE bits, pointers their address, enums their base
 * bits, records field by field) with h = (h ^ v) * 1099511628211 from
 * 0xcbf29ce484222325 (FNV-1a over 64-bit words), and returns a value
 * DERIVED from the hash (integers: the low bits; bool: bit 0; f64: h >> 11
 * as a double, f32: h >> 40; pointers: h & 0xfffffff0; record field j:
 * derived from mix(h, j)). The caller hashes the result the same way. The
 * generator computes both checksums itself (its own model of the values,
 * the bits and the derivations) and writes them as constants into both
 * sides, so a wrongly passed argument, a wrongly returned value or a model
 * bug all show up as `FAIL sig G <check>: got X want Y` lines.
 * The C side uses the header's names for records passed by value (the
 * header defines every type an export reaches), and spells enums as their
 * base type and pointers to records as `void *` (compatible C types; an
 * enum or record pointer that only travels through `...` is in no exported
 * signature, so the header need not define it).
 * The program prints `abi: K signatures, C checks, F failures`; it must
 * print exactly the expected line (F = 0).
 *
 * Each program is checked by a worker process (at most J at a time):
 *   1. arnoldc -c (exit 0; never an ICE); with --strict-c the kept C
 *      (abi.o.c) must pass `CC -std=c11 -Wall -Wextra -Wpedantic -Werror
 *      -O2 -fwrapv -fno-strict-aliasing <builtin-redeclaration flag> -c`;
 *   2. the header must compile alone (`CC -std=c11 -Wall -Wextra
 *      -Wpedantic -Werror -fsyntax-only`), the host compiles and links
 *      (with -fsanitize=$ARNOLDC_SANITIZE when that is set, as the object
 *      and the runtime archive then are), runs, and prints the expected line;
 *   3. with --x86 CLANG (x86-64 is compile-only on an arm64 Mac): the kept
 *      C must compile with `CLANG -target x86_64-linux-gnu -std=c11
 *      -fsyntax-only -Werror ...` (the generated TU includes only the
 *      freestanding headers clang provides) and the host (header included)
 *      with `CLANG -target x86_64-apple-macos11 ...` (the macOS SDK is
 *      universal). Running x86-64 is deferred to CI.
 * Without --arnoldc only the files are written (and the C side compiled
 * with -fsyntax-only against no header: nothing to check), which is how
 * the generator's own output is inspected.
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
    fputs("gen_abi: ", stderr);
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

static const char *bstr(Buf *b) {
    if (!b->d) bput(b, "", 0);
    return b->d;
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
/* The type model                                                           */
/* ------------------------------------------------------------------------ */

/* Integer types: ArnoldC spelling, C spelling, width, signedness. The C
 * spellings are the ones arnoldc emits (types.h "M6 KINDS"): c_ssize is
 * `long`, isize / usize are ptrdiff_t / size_t. */
typedef struct IntInfo {
    const char *arn, *c;
    unsigned bits;
    bool sign;
} IntInfo;

static const IntInfo INTS[] = {
    {"i8", "int8_t", 8, true},         {"i16", "int16_t", 16, true},
    {"i32", "int32_t", 32, true},      {"i64", "int64_t", 64, true},
    {"u8", "uint8_t", 8, false},       {"u16", "uint16_t", 16, false},
    {"u32", "uint32_t", 32, false},    {"u64", "uint64_t", 64, false},
    {"isize", "ptrdiff_t", 64, true},  {"usize", "size_t", 64, false},
    {"c_char", "char", 8, false /* target-defined: handled by bits only */},
    {"c_schar", "signed char", 8, true}, {"c_uchar", "unsigned char", 8, false},
    {"c_short", "short", 16, true},    {"c_ushort", "unsigned short", 16, false},
    {"c_int", "int", 32, true},        {"c_uint", "unsigned int", 32, false},
    {"c_long", "long", 64, true},      {"c_ulong", "unsigned long", 64, false},
    {"c_longlong", "long long", 64, true}, {"c_ulonglong", "unsigned long long", 64, false},
    {"c_size", "size_t", 64, false},   {"c_ssize", "long", 64, true},
    {"c_ptrdiff", "ptrdiff_t", 64, true},
};
#define INT_C_CHAR 10
#define N_FIXED_WIDTH 8 /* INTS[0..7]: the enum bases */

static const char *const UNSIGNED_ARN[] = {"u8", "u16", "u32", "u64"};
static const char *const UNSIGNED_C[] = {"uint8_t", "uint16_t", "uint32_t", "uint64_t"};
static unsigned width_index(unsigned bits) { return bits == 8 ? 0 : bits == 16 ? 1 : bits == 32 ? 2 : 3; }

/* Pointer types (besides pointers to records). */
typedef struct PtrInfo {
    const char *arn, *c;
} PtrInfo;
static const PtrInfo PTRS[] = {
    {"*u8", "uint8_t *"}, {"*const i32", "const int32_t *"}, {"*void", "void *"}, {"*const c_char", "const char *"},
};

typedef enum Kind { K_VOID, K_INT, K_BOOL, K_F32, K_F64, K_PTR, K_RECPTR, K_ENUM, K_REC } Kind;

typedef struct Ty {
    Kind k;
    unsigned idx; /* INTS / PTRS / enum / record index */
} Ty;

typedef struct EnumDef {
    unsigned base; /* INTS index, < N_FIXED_WIDTH */
} EnumDef;

typedef struct RecDef {
    Ty *fields;
    unsigned nfields;
} RecDef;

#define MAX_ENUMS 6
#define MAX_RECS 14
#define MAX_PARAMS 12
#define MAX_EXTRAS 8

typedef enum SigKind { S_FIXED, S_VARIADIC, S_VALIST } SigKind;

/* A value of the model: the exact bits of a scalar (zero-extended from its
 * width; for floats the double value too) or the field values of a record. */
typedef struct Val {
    Ty t;
    uint64_t bits;
    double d;
    struct Val *fields;
} Val;

typedef struct Sig {
    unsigned g; /* global signature number */
    SigKind kind;
    Ty params[MAX_PARAMS];
    unsigned nparams; /* FIXED: all; VARIADIC: the fixed ones; VALIST: 0 (n: c_int is implicit) */
    Ty extras[MAX_EXTRAS];
    unsigned nextras;
    unsigned k_read; /* VALIST: extras read before forwarding */
    Ty ret;
    Val pvals[MAX_PARAMS], evals[MAX_EXTRAS];
    uint64_t h, rh; /* argument hash, result hash */
} Sig;

typedef struct Prog {
    EnumDef enums[MAX_ENUMS];
    unsigned nenums;
    RecDef recs[MAX_RECS];
    unsigned nrecs;
    Sig *sigs;
    unsigned nsigs;
    unsigned checks;
} Prog;

/* ---- hashing model ---- */

#define FNV_OFFSET UINT64_C(0xcbf29ce484222325)
#define FNV_PRIME UINT64_C(1099511628211)

static uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * FNV_PRIME; }

static uint64_t mask_bits(unsigned bits) { return bits >= 64 ? ~UINT64_C(0) : (UINT64_C(1) << bits) - 1; }

static uint64_t f32_bits(double d) {
    float f = (float)d;
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

static uint64_t f64_bits(double d) {
    uint64_t u;
    memcpy(&u, &d, sizeof u);
    return u;
}

static unsigned ty_bits(const Prog *p, Ty t) {
    if (t.k == K_INT) return INTS[t.idx].bits;
    if (t.k == K_ENUM) return INTS[p->enums[t.idx].base].bits;
    return 64;
}

static uint64_t hash_val(const Prog *p, uint64_t h, const Val *v) {
    unsigned i;
    switch (v->t.k) {
    case K_INT:
    case K_ENUM:
    case K_BOOL:
    case K_PTR:
    case K_RECPTR: return mix(h, v->bits);
    case K_F32: return mix(h, f32_bits(v->d));
    case K_F64: return mix(h, f64_bits(v->d));
    case K_REC:
        for (i = 0; i < p->recs[v->t.idx].nfields; i++) h = hash_val(p, h, &v->fields[i]);
        return h;
    case K_VOID: break;
    }
    return h;
}

/* The value a callee returns for hash h (both sides derive it the same way). */
static Val derive(const Prog *p, Ty t, uint64_t h) {
    Val v;
    unsigned i;
    memset(&v, 0, sizeof v);
    v.t = t;
    switch (t.k) {
    case K_INT:
    case K_ENUM: v.bits = h & mask_bits(ty_bits(p, t)); break;
    case K_BOOL: v.bits = h & 1; break;
    case K_F64: v.d = (double)(h >> 11); break;
    case K_F32: v.d = (double)(float)(h >> 40); break;
    case K_PTR:
    case K_RECPTR: v.bits = h & UINT64_C(0xfffffff0); break;
    case K_REC:
        v.fields = xcalloc(p->recs[t.idx].nfields, sizeof *v.fields);
        for (i = 0; i < p->recs[t.idx].nfields; i++) v.fields[i] = derive(p, p->recs[t.idx].fields[i], mix(h, i));
        break;
    case K_VOID: break;
    }
    return v;
}

static void free_val(const Prog *p, Val *v) {
    unsigned i;
    if (v->t.k == K_REC && v->fields) {
        for (i = 0; i < p->recs[v->t.idx].nfields; i++) free_val(p, &v->fields[i]);
        free(v->fields);
        v->fields = NULL;
    }
}

/* ---- random types and values ---- */

static Ty ty(Kind k, unsigned idx) {
    Ty t;
    t.k = k;
    t.idx = idx;
    return t;
}

/* A scalar type (no records by value); recptr_ok: pointers to records. */
static Ty rnd_scalar(Rng *r, const Prog *p, bool recptr_ok) {
    unsigned x = below(r, 100);
    if (x < 45) return ty(K_INT, below(r, COUNT_OF(INTS)));
    if (x < 53) return ty(K_BOOL, 0);
    if (x < 63) return ty(K_F32, 0);
    if (x < 75) return ty(K_F64, 0);
    if (x < 85 && p->nenums) return ty(K_ENUM, below(r, p->nenums));
    if (x < 92 && recptr_ok && p->nrecs) return ty(K_RECPTR, below(r, p->nrecs));
    return ty(K_PTR, below(r, COUNT_OF(PTRS)));
}

static Ty rnd_value_type(Rng *r, const Prog *p, unsigned rec_pct) {
    if (p->nrecs && pct(r, rec_pct)) return ty(K_REC, below(r, p->nrecs));
    return rnd_scalar(r, p, true);
}

/* Promotion-stable types (C11 7.16.1.4: the last named parameter before
 * `...`; also every type @va_arg may read). */
static Ty rnd_stable(Rng *r) {
    static const unsigned ints[] = {2, 3, 6, 7, 8, 9, 15, 16, 17, 18, 19, 20, 21, 22, 23};
    unsigned x = below(r, 10);
    if (x < 7) return ty(K_INT, ints[below(r, COUNT_OF(ints))]);
    if (x < 9) return ty(K_F64, 0);
    return ty(K_PTR, below(r, COUNT_OF(PTRS)));
}

/* Is t changed by C's default argument promotions? */
static bool promotes(const Prog *p, Ty t) {
    return t.k == K_BOOL || t.k == K_F32 || ((t.k == K_INT || t.k == K_ENUM) && ty_bits(p, t) < 32);
}

static double rnd_float(Rng *r) {
    /* m * 2^-e: exact in f32 and f64 and printable exactly with %.*f */
    unsigned x = below(r, 20);
    long m;
    unsigned e;
    if (x == 0) return 0.0;
    if (x == 1) return -0.0;
    m = (long)below(r, 65536) - 32768;
    e = 1 + below(r, 8);
    return (double)m / (double)(1u << e);
}

static Val rnd_val(Rng *r, const Prog *p, Ty t) {
    Val v;
    unsigned i;
    memset(&v, 0, sizeof v);
    v.t = t;
    switch (t.k) {
    case K_INT:
    case K_ENUM: {
        unsigned bits = ty_bits(p, t), x = below(r, 8);
        uint64_t b = rng_next(r);
        if (x == 0) b = 0;
        else if (x == 1) b = ~UINT64_C(0);                /* -1 / max */
        else if (x == 2) b = UINT64_C(1) << (bits - 1);    /* min / sign bit */
        else if (x == 3) b = (UINT64_C(1) << (bits - 1)) - 1;
        else if (x == 4) b = 1 + below(r, 100);
        v.bits = b & mask_bits(bits);
        break;
    }
    case K_BOOL: v.bits = below(r, 2); break;
    case K_F32:
    case K_F64: v.d = rnd_float(r); break;
    case K_PTR:
    case K_RECPTR: v.bits = (UINT64_C(4096) + (uint64_t)below(r, 1u << 20)) * 16; break;
    case K_REC:
        v.fields = xcalloc(p->recs[t.idx].nfields, sizeof *v.fields);
        for (i = 0; i < p->recs[t.idx].nfields; i++) v.fields[i] = rnd_val(r, p, p->recs[t.idx].fields[i]);
        break;
    case K_VOID: break;
    }
    return v;
}

/* Records (declared in index order; a record holds earlier ones by value,
 * so there is never a by-value cycle). */
static void gen_records(Rng *r, Prog *p) {
    unsigned i, j;
    p->nenums = 2 + below(r, MAX_ENUMS - 1);
    for (i = 0; i < p->nenums; i++) p->enums[i].base = i < N_FIXED_WIDTH ? (i * 3 + below(r, 8)) % N_FIXED_WIDTH : 0;
    p->nrecs = 6 + below(r, MAX_RECS - 5);
    for (i = 0; i < p->nrecs; i++) {
        RecDef *d = &p->recs[i];
        unsigned shape = i < 6 ? i : below(r, 8), n;
        switch (shape) {
        case 0: /* small integer record (<= 16 bytes) */
            n = 1 + below(r, 3);
            d->fields = xcalloc(n, sizeof *d->fields);
            for (j = 0; j < n; j++) d->fields[j] = ty(K_INT, below(r, COUNT_OF(INTS)));
            if (n == 3) d->fields[2] = ty(K_INT, 4 + below(r, 2)); /* keep it small */
            break;
        case 1: /* HFA of f32 */
        case 2: /* HFA of f64 */
            n = 1 + below(r, 4);
            d->fields = xcalloc(n, sizeof *d->fields);
            for (j = 0; j < n; j++) d->fields[j] = ty(shape == 1 ? K_F32 : K_F64, 0);
            break;
        case 3: /* large record (> 16 bytes) */
            n = 3 + below(r, 6);
            d->fields = xcalloc(n, sizeof *d->fields);
            for (j = 0; j < n; j++) d->fields[j] = j < 3 ? ty(K_INT, 3 + 4 * below(r, 2)) : rnd_scalar(r, p, i > 0);
            break;
        case 4: /* mixed float / integer */
            n = 2;
            d->fields = xcalloc(n, sizeof *d->fields);
            d->fields[0] = ty(pct(r, 50) ? K_F32 : K_F64, 0);
            d->fields[1] = ty(K_INT, below(r, COUNT_OF(INTS)));
            if (pct(r, 50)) {
                Ty tmp = d->fields[0];
                d->fields[0] = d->fields[1];
                d->fields[1] = tmp;
            }
            break;
        case 5: /* bools, chars, enums, pointers */
            n = 2 + below(r, 4);
            d->fields = xcalloc(n, sizeof *d->fields);
            for (j = 0; j < n; j++) {
                unsigned x = below(r, 4);
                d->fields[j] = x == 0   ? ty(K_BOOL, 0)
                               : x == 1 ? ty(K_INT, INT_C_CHAR)
                               : x == 2 ? ty(K_ENUM, below(r, p->nenums))
                                        : ty(K_PTR, below(r, COUNT_OF(PTRS)));
            }
            break;
        case 6: /* nesting: an HFA inside an HFA, or any earlier record */
            if (i > 0 && (p->recs[1].fields[0].k == K_F32) && pct(r, 50)) {
                n = 1 + below(r, 2);
                d->fields = xcalloc(n + 1, sizeof *d->fields);
                d->fields[0] = ty(K_REC, 1);
                for (j = 1; j <= n && p->recs[1].nfields + j <= 4; j++) d->fields[j] = ty(K_F32, 0);
                n = j;
            } else {
                n = 1 + below(r, 3);
                d->fields = xcalloc(n, sizeof *d->fields);
                for (j = 0; j < n; j++) d->fields[j] = j == 0 ? ty(K_REC, below(r, i)) : rnd_scalar(r, p, true);
            }
            break;
        default: /* anything */
            n = 1 + below(r, 6);
            d->fields = xcalloc(n, sizeof *d->fields);
            for (j = 0; j < n; j++) d->fields[j] = (i > 0 && pct(r, 20)) ? ty(K_REC, below(r, i)) : rnd_scalar(r, p, true);
            break;
        }
        d->nfields = n;
    }
}

static void gen_sig(Rng *r, Prog *p, Sig *s, unsigned g) {
    unsigned i, x = below(r, 100);
    memset(s, 0, sizeof *s);
    s->g = g;
    s->kind = x < 60 ? S_FIXED : x < 85 ? S_VARIADIC : S_VALIST;
    if (s->kind == S_FIXED) {
        s->nparams = below(r, 100) < 10 ? 0 : 1 + below(r, MAX_PARAMS);
        for (i = 0; i < s->nparams; i++) s->params[i] = rnd_value_type(r, p, 25);
    } else if (s->kind == S_VARIADIC) {
        s->nparams = 1 + below(r, 3);
        for (i = 0; i + 1 < s->nparams; i++) s->params[i] = rnd_value_type(r, p, 20);
        s->params[s->nparams - 1] = rnd_stable(r);
        s->nextras = 1 + below(r, MAX_EXTRAS);
        for (i = 0; i < s->nextras; i++) s->extras[i] = rnd_scalar(r, p, true);
    } else {
        s->nextras = 1 + below(r, MAX_EXTRAS);
        for (i = 0; i < s->nextras; i++) s->extras[i] = rnd_scalar(r, p, true);
        s->k_read = below(r, s->nextras + 1);
    }
    if (s->kind == S_VALIST) s->ret = ty(K_INT, 7); /* u64 */
    else if (pct(r, 12)) s->ret = ty(K_VOID, 0);
    else s->ret = rnd_value_type(r, p, 35);
    for (i = 0; i < s->nparams; i++) s->pvals[i] = rnd_val(r, p, s->params[i]);
    for (i = 0; i < s->nextras; i++) s->evals[i] = rnd_val(r, p, s->extras[i]);
    /* the model */
    {
        uint64_t h = FNV_OFFSET;
        if (s->kind == S_VALIST) h = mix(h, s->nextras);
        for (i = 0; i < s->nparams; i++) h = hash_val(p, h, &s->pvals[i]);
        for (i = 0; i < s->nextras; i++) h = hash_val(p, h, &s->evals[i]);
        s->h = h;
        if (s->kind == S_VALIST) {
            s->rh = h; /* fwd returns a ^ b ^ h == h */
        } else if (s->ret.k != K_VOID) {
            Val rv = derive(p, s->ret, h);
            s->rh = hash_val(p, FNV_OFFSET, &rv);
            free_val(p, &rv);
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Spelling                                                                 */
/* ------------------------------------------------------------------------ */

/* The C name of a user type: mangle_user_type(module path, name) of
 * src/emit/mangle.c, with the module path "abi" (the root's file stem):
 * "t_" + seg("abi") + "__" + seg(name), seg = length + encoded bytes. */
static void seg(Buf *b, const char *s) {
    Buf e = {0};
    size_t i;
    for (i = 0; s[i]; i++) {
        unsigned char ch = (unsigned char)s[i];
        bool alnum = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
        if (ch == '_') bputs(&e, "__");
        else if (alnum && !(i == 0 && ch >= '0' && ch <= '9')) bput(&e, (const char *)&s[i], 1);
        else bprintf(&e, "_x%02x", ch);
    }
    bprintf(b, "%zu%s", e.n, bstr(&e));
    bfree(&e);
}

static void c_user_type(Buf *b, const char *name) {
    bputs(b, "t_");
    seg(b, "abi");
    bputs(b, "__");
    seg(b, name);
}

static void arn_type(Buf *b, Ty t) {
    switch (t.k) {
    case K_VOID: bputs(b, "void"); break;
    case K_INT: bputs(b, INTS[t.idx].arn); break;
    case K_BOOL: bputs(b, "bool"); break;
    case K_F32: bputs(b, "f32"); break;
    case K_F64: bputs(b, "f64"); break;
    case K_PTR: bputs(b, PTRS[t.idx].arn); break;
    case K_RECPTR: bprintf(b, "*Rec%u", t.idx); break;
    case K_ENUM: bprintf(b, "Enm%u", t.idx); break;
    case K_REC: bprintf(b, "Rec%u", t.idx); break;
    }
}

/* The C side's spelling. Records by value use the header's names (every
 * record passed by value is reachable from an exported signature, so the
 * header defines it); an enum is spelled as its base type and a pointer
 * to a record as void * (the header has those types only when an export
 * reaches them; the C types are compatible either way). */
static void c_type_p(Buf *b, const Prog *p, Ty t) {
    char name[32];
    switch (t.k) {
    case K_VOID: bputs(b, "void"); break;
    case K_INT: bputs(b, INTS[t.idx].c); break;
    case K_BOOL: bputs(b, "bool"); break;
    case K_F32: bputs(b, "float"); break;
    case K_F64: bputs(b, "double"); break;
    case K_PTR: bputs(b, PTRS[t.idx].c); break;
    case K_RECPTR: bputs(b, "void *"); break;
    case K_ENUM: bputs(b, INTS[p->enums[t.idx].base].c); break;
    case K_REC:
        snprintf(name, sizeof name, "Rec%u", t.idx);
        c_user_type(b, name);
        break;
    }
}

/* C spelling followed by a declarator name (pointer types end in '*'). */
static void c_decl(Buf *b, const Prog *p, Ty t, const char *name) {
    size_t before = b->n;
    c_type_p(b, p, t);
    if (b->n > before && b->d[b->n - 1] == '*') bputs(b, name);
    else bprintf(b, " %s", name);
}

/* The promoted C / ArnoldC type an extra argument of type t is read as. */
static void c_promoted(Buf *b, const Prog *p, Ty t) {
    if (t.k == K_F32) bputs(b, "double");
    else if (promotes(p, t)) bputs(b, "int");
    else c_type_p(b, p, t);
}

static void arn_promoted(Buf *b, const Prog *p, Ty t) {
    if (t.k == K_F32) bputs(b, "f64");
    else if (promotes(p, t)) bputs(b, "c_int");
    else arn_type(b, t);
}

static void fmt_float(Buf *b, double d) {
    char tmp[64];
    int e;
    if (d == 0.0) {
        bputs(b, (f64_bits(d) >> 63) ? "-0.0" : "0.0");
        return;
    }
    for (e = 1; e <= 8; e++) {
        snprintf(tmp, sizeof tmp, "%.*f", e, d);
        if (strtod(tmp, NULL) == d) break;
    }
    bputs(b, tmp);
}

/* An integer value as a decimal in its type's range. */
static void int_dec(Buf *b, uint64_t bits, unsigned width, bool sign) {
    if (sign && width < 64 && (bits >> (width - 1)) & 1) {
        uint64_t mag = (~bits + 1) & mask_bits(width);
        bprintf(b, "-%" PRIu64, mag);
    } else if (sign && width == 64 && (bits >> 63)) {
        uint64_t mag = ~bits + 1;
        bprintf(b, "-%" PRIu64, mag);
    } else {
        bprintf(b, "%" PRIu64, bits);
    }
}

/* ArnoldC expression for a value. typed: the expression must have the
 * value's own type even without a target (arguments to `...`). */
static void arn_val(Buf *b, const Prog *p, const Val *v, bool typed) {
    unsigned i;
    switch (v->t.k) {
    case K_INT:
        if (v->t.idx == INT_C_CHAR) {
            bprintf(b, "I'M A COP YOU IDIOT(c_char, I'M A COP YOU IDIOT(u8, %" PRIu64 "))", v->bits);
        } else if (typed) {
            bprintf(b, "I'M A COP YOU IDIOT(%s, ", INTS[v->t.idx].arn);
            int_dec(b, v->bits, INTS[v->t.idx].bits, INTS[v->t.idx].sign);
            bputs(b, ")");
        } else {
            int_dec(b, v->bits, INTS[v->t.idx].bits, INTS[v->t.idx].sign);
        }
        break;
    case K_ENUM: {
        unsigned base = p->enums[v->t.idx].base;
        bprintf(b, "I'M A COP YOU IDIOT(Enm%u, I'M A COP YOU IDIOT(%s, ", v->t.idx, INTS[base].arn);
        int_dec(b, v->bits, INTS[base].bits, INTS[base].sign);
        bputs(b, "))");
        break;
    }
    case K_BOOL:
        if (typed) bprintf(b, "I'M A COP YOU IDIOT(bool, %" PRIu64 ")", v->bits);
        else bputs(b, v->bits ? "@NO PROBLEMO" : "@I LIED");
        break;
    case K_F32:
    case K_F64:
        if (typed) {
            bprintf(b, "I'M A COP YOU IDIOT(%s, ", v->t.k == K_F32 ? "f32" : "f64");
            fmt_float(b, v->d);
            bputs(b, ")");
        } else {
            fmt_float(b, v->d);
        }
        break;
    case K_PTR:
    case K_RECPTR:
        bputs(b, "I'M A COP YOU IDIOT(");
        arn_type(b, v->t);
        bprintf(b, ", I'M A COP YOU IDIOT(usize, %" PRIu64 "))", v->bits);
        break;
    case K_REC:
        bprintf(b, "Rec%u{", v->t.idx);
        for (i = 0; i < p->recs[v->t.idx].nfields; i++) {
            if (i) bputs(b, ", ");
            arn_val(b, p, &v->fields[i], false);
        }
        bputs(b, "}");
        break;
    case K_VOID: break;
    }
}

static void c_val(Buf *b, const Prog *p, const Val *v) {
    unsigned i;
    switch (v->t.k) {
    case K_INT:
    case K_ENUM:
        bputs(b, "((");
        c_type_p(b, p, v->t);
        bprintf(b, ")UINT64_C(0x%" PRIx64 "))", v->bits);
        break;
    case K_BOOL: bputs(b, v->bits ? "true" : "false"); break;
    case K_F32:
        bputs(b, "(float)");
        fmt_float(b, v->d);
        break;
    case K_F64: fmt_float(b, v->d); break;
    case K_PTR:
    case K_RECPTR:
        bputs(b, "((");
        c_type_p(b, p, v->t);
        bprintf(b, ")(uintptr_t)UINT64_C(0x%" PRIx64 "))", v->bits);
        break;
    case K_REC:
        bputs(b, "((");
        c_type_p(b, p, v->t);
        bputs(b, "){");
        for (i = 0; i < p->recs[v->t.idx].nfields; i++) {
            if (i) bputs(b, ", ");
            c_val(b, p, &v->fields[i]);
        }
        bputs(b, "})");
        break;
    case K_VOID: break;
    }
}

/* ArnoldC: the new hash after mixing value expression x of type t into h. */
static void arn_hash(Buf *b, const Prog *p, Ty t, const char *h, const char *x) {
    switch (t.k) {
    case K_INT:
    case K_ENUM:
        bprintf(b, "mix(%s, I'M A COP YOU IDIOT(u64, I'M A COP YOU IDIOT(%s, %s)))", h,
                UNSIGNED_ARN[width_index(ty_bits(p, t))], x);
        break;
    case K_BOOL: bprintf(b, "mix(%s, I'M A COP YOU IDIOT(u64, %s))", h, x); break;
    case K_F32: bprintf(b, "mix(%s, fb32(%s))", h, x); break;
    case K_F64: bprintf(b, "mix(%s, fb64(%s))", h, x); break;
    case K_PTR:
    case K_RECPTR: bprintf(b, "mix(%s, I'M A COP YOU IDIOT(u64, I'M A COP YOU IDIOT(usize, %s)))", h, x); break;
    case K_REC: bprintf(b, "hash_Rec%u(%s, %s)", t.idx, h, x); break;
    case K_VOID: break;
    }
}

static void c_hash(Buf *b, const Prog *p, Ty t, const char *h, const char *x) {
    switch (t.k) {
    case K_INT:
    case K_ENUM: bprintf(b, "mix(%s, (uint64_t)(%s)(%s))", h, UNSIGNED_C[width_index(ty_bits(p, t))], x); break;
    case K_BOOL: bprintf(b, "mix(%s, (uint64_t)(%s))", h, x); break;
    case K_F32: bprintf(b, "mix(%s, fb32(%s))", h, x); break;
    case K_F64: bprintf(b, "mix(%s, fb64(%s))", h, x); break;
    case K_PTR:
    case K_RECPTR: bprintf(b, "mix(%s, (uint64_t)(uintptr_t)(%s))", h, x); break;
    case K_REC: bprintf(b, "hash_Rec%u(%s, %s)", t.idx, h, x); break;
    case K_VOID: break;
    }
}

/* ArnoldC / C: the derived value of type t from hash expression hx. */
static void arn_derive(Buf *b, const Prog *p, Ty t, const char *hx) {
    switch (t.k) {
    case K_INT: bprintf(b, "I'M A COP YOU IDIOT(%s, %s)", INTS[t.idx].arn, hx); break;
    case K_ENUM:
        bprintf(b, "I'M A COP YOU IDIOT(Enm%u, I'M A COP YOU IDIOT(%s, %s))", t.idx, INTS[p->enums[t.idx].base].arn,
                hx);
        break;
    case K_BOOL: bprintf(b, "(%s & 1) != 0", hx); break;
    case K_F64: bprintf(b, "I'M A COP YOU IDIOT(f64, %s >> 11)", hx); break;
    case K_F32: bprintf(b, "I'M A COP YOU IDIOT(f32, %s >> 40)", hx); break;
    case K_PTR:
    case K_RECPTR:
        bputs(b, "I'M A COP YOU IDIOT(");
        arn_type(b, t);
        bprintf(b, ", I'M A COP YOU IDIOT(usize, %s & 4294967280))", hx);
        break;
    case K_REC: bprintf(b, "mk_Rec%u(%s)", t.idx, hx); break;
    case K_VOID: break;
    }
}

static void c_derive(Buf *b, const Prog *p, Ty t, const char *hx) {
    switch (t.k) {
    case K_INT:
    case K_ENUM:
        bputs(b, "(");
        c_type_p(b, p, t);
        bprintf(b, ")(%s)", hx);
        break;
    case K_BOOL: bprintf(b, "((%s) & 1) != 0", hx); break;
    case K_F64: bprintf(b, "(double)((%s) >> 11)", hx); break;
    case K_F32: bprintf(b, "(float)((%s) >> 40)", hx); break;
    case K_PTR:
    case K_RECPTR:
        bputs(b, "(");
        c_type_p(b, p, t);
        bprintf(b, ")(uintptr_t)((%s) & UINT64_C(0xfffffff0))", hx);
        break;
    case K_REC: bprintf(b, "mk_Rec%u(%s)", t.idx, hx); break;
    case K_VOID: break;
    }
}

/* ------------------------------------------------------------------------ */
/* Writing one program                                                      */
/* ------------------------------------------------------------------------ */

static void arn_params(Buf *b, const Sig *s, bool variadic) {
    unsigned i;
    bputs(b, "(");
    if (s->kind == S_VALIST) bputs(b, "n: c_int");
    for (i = 0; i < s->nparams; i++) {
        if (i) bputs(b, ", ");
        bprintf(b, "p%u: ", i);
        arn_type(b, s->params[i]);
    }
    if (variadic) bputs(b, ", ...");
    bputs(b, ")");
}

static void arn_ret(Buf *b, Ty t) {
    if (t.k == K_VOID) return;
    bputs(b, " GIVE THESE PEOPLE AIR ");
    arn_type(b, t);
}

static void arn_fn_type(Buf *b, const Sig *s, bool variadic) {
    unsigned i;
    bputs(b, "fn(");
    for (i = 0; i < s->nparams; i++) {
        if (i) bputs(b, ", ");
        arn_type(b, s->params[i]);
    }
    if (variadic) bputs(b, ", ...");
    bputs(b, ") ");
    arn_type(b, s->ret);
}

static void c_params(Buf *b, const Prog *p, const Sig *s, bool variadic, bool names) {
    unsigned i;
    char nm[16];
    bputs(b, "(");
    if (s->kind == S_VALIST) bputs(b, names ? "int n" : "int");
    for (i = 0; i < s->nparams; i++) {
        if (i) bputs(b, ", ");
        snprintf(nm, sizeof nm, "p%u", i);
        if (names) c_decl(b, p, s->params[i], nm);
        else c_type_p(b, p, s->params[i]);
    }
    if (variadic) bputs(b, ", ...");
    if (s->nparams == 0 && s->kind != S_VALIST) bputs(b, "void");
    bputs(b, ")");
}

/* Argument lists: fixed values, then extras (typed). */
static void arn_args(Buf *b, const Prog *p, const Sig *s) {
    unsigned i;
    bool first = true;
    bputs(b, "(");
    if (s->kind == S_VALIST) {
        bprintf(b, "%u", s->nextras);
        first = false;
    }
    for (i = 0; i < s->nparams; i++) {
        if (!first) bputs(b, ", ");
        first = false;
        arn_val(b, p, &s->pvals[i], false);
    }
    for (i = 0; i < s->nextras; i++) {
        if (!first) bputs(b, ", ");
        first = false;
        arn_val(b, p, &s->evals[i], true);
    }
    bputs(b, ")");
}

static void c_args(Buf *b, const Prog *p, const Sig *s) {
    unsigned i;
    bool first = true;
    bputs(b, "(");
    if (s->kind == S_VALIST) {
        bprintf(b, "%u", s->nextras);
        first = false;
    }
    for (i = 0; i < s->nparams; i++) {
        if (!first) bputs(b, ", ");
        first = false;
        c_val(b, p, &s->pvals[i]);
    }
    for (i = 0; i < s->nextras; i++) {
        if (!first) bputs(b, ", ");
        first = false;
        c_val(b, p, &s->evals[i]);
    }
    bputs(b, ")");
}

/* ArnoldC statements hashing the fixed parameters into `h`. */
static void arn_hash_params(Buf *b, const Prog *p, const Sig *s) {
    unsigned i;
    char nm[16];
    if (s->kind == S_VALIST) bputs(b, "    GET TO THE CHOPPER h HERE IS MY INVITATION mix(h, I'M A COP YOU IDIOT(u64, I'M A COP YOU IDIOT(u32, n)))\n");
    for (i = 0; i < s->nparams; i++) {
        snprintf(nm, sizeof nm, "p%u", i);
        bputs(b, "    GET TO THE CHOPPER h HERE IS MY INVITATION ");
        arn_hash(b, p, s->params[i], "h", nm);
        bputs(b, "\n");
    }
}

/* ArnoldC statements reading extras [from, to) with @va_arg into `h`. */
static void arn_read_extras(Buf *b, const Prog *p, const Sig *s, unsigned from, unsigned to) {
    unsigned i;
    char nm[16];
    for (i = from; i < to; i++) {
        Ty t = s->extras[i];
        snprintf(nm, sizeof nm, "x%u", i);
        bprintf(b, "    HEY CHRISTMAS TREE %s: ", nm);
        arn_type(b, t);
        bputs(b, " YOU SET US UP ");
        if (t.k == K_BOOL) {
            bputs(b, "@va_arg(c_int) != 0");
        } else if (promotes(p, t)) {
            bputs(b, "I'M A COP YOU IDIOT(");
            arn_type(b, t);
            bputs(b, ", @va_arg(");
            arn_promoted(b, p, t);
            bputs(b, "))");
        } else {
            bputs(b, "@va_arg(");
            arn_type(b, t);
            bputs(b, ")");
        }
        bputs(b, "\n    GET TO THE CHOPPER h HERE IS MY INVITATION ");
        arn_hash(b, p, t, "h", nm);
        bputs(b, "\n");
    }
}

static void c_read_extras(Buf *b, const Prog *p, const Sig *s, unsigned from, unsigned to) {
    unsigned i;
    char nm[16];
    for (i = from; i < to; i++) {
        Ty t = s->extras[i];
        snprintf(nm, sizeof nm, "x%u", i);
        bputs(b, "    {\n        ");
        c_decl(b, p, t, nm);
        bputs(b, " = ");
        if (t.k == K_BOOL) {
            bputs(b, "va_arg(ap, int) != 0");
        } else {
            bputs(b, "(");
            c_type_p(b, p, t);
            bputs(b, ")va_arg(ap, ");
            c_promoted(b, p, t);
            bputs(b, ")");
        }
        bputs(b, ";\n        h = ");
        c_hash(b, p, t, "h", nm);
        bputs(b, ";\n    }\n");
    }
}

static void arn_check(Buf *b, unsigned g, const char *what, const char *got, uint64_t want) {
    bprintf(b, "    GET TO THE CHOPPER fails GET UP check(%u, \"%s\", %s, %" PRIu64 ")\n", g, what, got, want);
}

static void c_check(Buf *b, unsigned g, const char *what, const char *got, uint64_t want) {
    bprintf(b, "        fails += check(%u, \"%s\", %s, UINT64_C(%" PRIu64 "));\n", g, what, got, want);
}

/* hash-of-result expression for local `var` of type t (from the offset). */
static char *arn_result_hash(const Prog *p, Ty t, const char *var) {
    Buf b = {0};
    arn_hash(&b, p, t, "14695981039346656037", var);
    return b.d;
}

static char *c_result_hash(const Prog *p, Ty t, const char *var) {
    Buf b = {0};
    c_hash(&b, p, t, "UINT64_C(0xcbf29ce484222325)", var);
    return b.d;
}

/* Records passed by value somewhere (and the records they hold by value):
 * the ones the generated header defines, so the only ones the C side may
 * name. Index order is a by-value dependency order, so one backward pass
 * closes the set. */
static void byvalue_records(const Prog *p, bool *used) {
    unsigned i, j;
    memset(used, 0, MAX_RECS * sizeof *used);
    for (i = 0; i < p->nsigs; i++) {
        const Sig *s = &p->sigs[i];
        for (j = 0; j < s->nparams; j++)
            if (s->params[j].k == K_REC) used[s->params[j].idx] = true;
        if (s->ret.k == K_REC) used[s->ret.idx] = true;
    }
    for (i = p->nrecs; i-- > 0;)
        if (used[i])
            for (j = 0; j < p->recs[i].nfields; j++)
                if (p->recs[i].fields[j].k == K_REC) used[p->recs[i].fields[j].idx] = true;
}

static void write_program(const Prog *p, Buf *arn, Buf *c, Buf *expected, unsigned index) {
    unsigned i, j, si;
    Buf run = {0}, host = {0};
    unsigned checks = 0;
    bool byval[MAX_RECS];
    byvalue_records(p, byval);

    /* ---------------- ArnoldC side ---------------- */
    bprintf(arn, "// Generated by tests/gen/gen_abi.c (program %u) - the ArnoldC side; see host.c.\n", index);
    bputs(arn, "// Built with `arnoldc -c --emit-header=abi.h`: a library (no IT'S SHOWTIME).\n\n");
    for (i = 0; i < p->nenums; i++) {
        bprintf(arn, "CRUSH YOUR ENEMIES Enm%u: %s\n    M%u_A\n    M%u_B YOU SET US UP 1\nHEAR THE LAMENTATION OF THEIR WOMEN\n\n",
                i, INTS[p->enums[i].base].arn, i, i);
    }
    for (i = 0; i < p->nrecs; i++) {
        bprintf(arn, "I'M A CYBERNETIC ORGANISM Rec%u\n", i);
        for (j = 0; j < p->recs[i].nfields; j++) {
            bprintf(arn, "    HEY CHRISTMAS TREE x%u: ", j);
            arn_type(arn, p->recs[i].fields[j]);
            bputs(arn, "\n");
        }
        bputs(arn, "LIVING TISSUE OVER A METAL ENDOSKELETON\n\n");
    }
    bputs(arn,
          "WE'RE TWINS Bits32\n    HEY CHRISTMAS TREE f: f32\n    HEY CHRISTMAS TREE u: u32\nWE'RE BASICALLY THE SAME\n\n"
          "WE'RE TWINS Bits64\n    HEY CHRISTMAS TREE f: f64\n    HEY CHRISTMAS TREE u: u64\nWE'RE BASICALLY THE SAME\n\n"
          "LISTEN TO ME VERY CAREFULLY mix(h: u64, v: u64) GIVE THESE PEOPLE AIR u64\n"
          "    I'LL BE BACK (h ^ v) * 1099511628211\nHASTA LA VISTA, BABY\n\n"
          "LISTEN TO ME VERY CAREFULLY fb32(x: f32) GIVE THESE PEOPLE AIR u64\n"
          "    HEY CHRISTMAS TREE w: Bits32\n    GET TO THE CHOPPER w.f HERE IS MY INVITATION x\n"
          "    I'LL BE BACK w.u\nHASTA LA VISTA, BABY\n\n"
          "LISTEN TO ME VERY CAREFULLY fb64(x: f64) GIVE THESE PEOPLE AIR u64\n"
          "    HEY CHRISTMAS TREE w: Bits64\n    GET TO THE CHOPPER w.f HERE IS MY INVITATION x\n"
          "    I'LL BE BACK w.u\nHASTA LA VISTA, BABY\n\n"
          "LISTEN TO ME VERY CAREFULLY check(sig: i32, what: str, got: u64, want: u64) GIVE THESE PEOPLE AIR c_int\n"
          "    BECAUSE I'M GOING TO SAY PLEASE got != want\n"
          "        TALK TO THE HAND \"FAIL sig \", sig, \" \", what, \": got \", got, \" want \", want\n"
          "        I'LL BE BACK 1\n    YOU HAVE NO RESPECT FOR LOGIC\n    I'LL BE BACK 0\nHASTA LA VISTA, BABY\n\n"
          "// the C callees' argument hash (a C global: an extern variable)\n"
          "I'M A FRIEND OF SARAH CONNOR abi_c_last: u64\n\n"
          "HEY CHRISTMAS TREE last_hash: u64\n\n"
          "@export(\"arn_last_hash\")\n"
          "LISTEN TO ME VERY CAREFULLY get_last_hash() GIVE THESE PEOPLE AIR u64\n"
          "    I'LL BE BACK last_hash\nHASTA LA VISTA, BABY\n\n");
    for (i = 0; i < p->nrecs; i++) {
        bprintf(arn, "LISTEN TO ME VERY CAREFULLY hash_Rec%u(h0: u64, r: Rec%u) GIVE THESE PEOPLE AIR u64\n", i, i);
        bputs(arn, "    HEY CHRISTMAS TREE h: u64 YOU SET US UP h0\n");
        for (j = 0; j < p->recs[i].nfields; j++) {
            char x[16];
            snprintf(x, sizeof x, "r.x%u", j);
            bputs(arn, "    GET TO THE CHOPPER h HERE IS MY INVITATION ");
            arn_hash(arn, p, p->recs[i].fields[j], "h", x);
            bputs(arn, "\n");
        }
        bputs(arn, "    I'LL BE BACK h\nHASTA LA VISTA, BABY\n\n");
        bprintf(arn, "LISTEN TO ME VERY CAREFULLY mk_Rec%u(h: u64) GIVE THESE PEOPLE AIR Rec%u\n    I'LL BE BACK Rec%u{", i,
                i, i);
        for (j = 0; j < p->recs[i].nfields; j++) {
            char hx[32];
            snprintf(hx, sizeof hx, "mix(h, %u)", j);
            bputs(arn, j ? ",\n        " : "\n        ");
            arn_derive(arn, p, p->recs[i].fields[j], hx);
        }
        bputs(arn, "}\nHASTA LA VISTA, BABY\n\n");
    }

    /* ---------------- C side: prelude ---------------- */
    bprintf(c, "/* Generated by tests/gen/gen_abi.c (program %u) - the C side of abi.arnoldc. */\n", index);
    bputs(c, "#include <inttypes.h>\n#include <stdarg.h>\n#include <stdbool.h>\n#include <stddef.h>\n"
             "#include <stdint.h>\n#include <stdio.h>\n#include <string.h>\n\n#include \"abi.h\"\n\n"
             "uint64_t abi_c_last; /* ArnoldC: I'M A FRIEND OF SARAH CONNOR abi_c_last: u64 */\n\n"
             "static inline uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * UINT64_C(1099511628211); }\n"
             "static inline uint64_t fb32(float f) { uint32_t u; memcpy(&u, &f, sizeof u); return u; }\n"
             "static inline uint64_t fb64(double d) { uint64_t u; memcpy(&u, &d, sizeof u); return u; }\n"
             "static inline int check(unsigned sig, const char *what, uint64_t got, uint64_t want) {\n"
             "    if (got == want) return 0;\n"
             "    printf(\"FAIL sig %u %s: got %\" PRIu64 \" want %\" PRIu64 \"\\n\", sig, what, got, want);\n"
             "    return 1;\n}\n\n");
    for (i = 0; i < p->nrecs; i++) {
        char nm[16];
        if (!byval[i]) continue;
        snprintf(nm, sizeof nm, "Rec%u", i);
        bprintf(c, "static inline uint64_t hash_Rec%u(uint64_t h, ", i);
        c_user_type(c, nm);
        bputs(c, " r) {\n");
        for (j = 0; j < p->recs[i].nfields; j++) {
            char x[16];
            snprintf(x, sizeof x, "r.f_x%u", j);
            bputs(c, "    h = ");
            c_hash(c, p, p->recs[i].fields[j], "h", x);
            bputs(c, ";\n");
        }
        bputs(c, "    return h;\n}\n");
        bputs(c, "static inline ");
        c_user_type(c, nm);
        bprintf(c, " mk_Rec%u(uint64_t h) {\n    ", i);
        c_user_type(c, nm);
        bputs(c, " r;\n");
        for (j = 0; j < p->recs[i].nfields; j++) {
            char hx[32];
            snprintf(hx, sizeof hx, "mix(h, %u)", j);
            bprintf(c, "    r.f_x%u = ", j);
            c_derive(c, p, p->recs[i].fields[j], hx);
            bputs(c, ";\n");
        }
        bputs(c, "    return r;\n}\n\n");
    }

    /* ---------------- per signature ---------------- */
    bputs(&host, "int main(void) {\n    int fails = arn_run_all();\n    (void)fb32;\n    (void)fb64;\n");
    for (i = 0; i < p->nrecs; i++)
        if (byval[i]) bprintf(&host, "    (void)hash_Rec%u;\n    (void)mk_Rec%u;\n", i, i);
    bputs(&run, "@export(\"arn_run_all\")\nLISTEN TO ME VERY CAREFULLY run_all() GIVE THESE PEOPLE AIR c_int\n"
                "    HEY CHRISTMAS TREE fails: c_int\n");
    for (si = 0; si < p->nsigs; si++) {
        const Sig *s = &p->sigs[si];
        unsigned g = s->g;
        bool has_ret = s->ret.k != K_VOID;
        char lbl[64];
        bprintf(arn, "SHUT UP signature %u (%s)\n", g,
                s->kind == S_FIXED ? "fixed" : s->kind == S_VARIADIC ? "variadic" : "va_list forwarding");
        bprintf(c, "/* signature %u */\n", g);
        bprintf(&run, "    SHUT UP signature %u\n", g);
        bprintf(&host, "    { /* signature %u */\n", g);
        if (s->kind == S_FIXED || s->kind == S_VARIADIC) {
            bool v = s->kind == S_VARIADIC;
            const char *cname = v ? "c_var" : "c_fix", *aname = v ? "v" : "f", *ename = v ? "arn_var" : "arn_fix";
            /* ArnoldC: extern for the C callee, the callback taker, the callee */
            bprintf(arn, "I'M A FRIEND OF SARAH CONNOR %s_%u", cname, g);
            arn_params(arn, s, v);
            arn_ret(arn, s->ret);
            bputs(arn, "\n");
            if (!v) {
                bprintf(arn, "I'M A FRIEND OF SARAH CONNOR c_cb_%u(cb: ", g);
                arn_fn_type(arn, s, false);
                bputs(arn, ") GIVE THESE PEOPLE AIR u64\n");
            }
            bprintf(arn, "@export(\"%s_%u\")\nLISTEN TO ME VERY CAREFULLY %s_%u", ename, g, aname, g);
            arn_params(arn, s, v);
            arn_ret(arn, s->ret);
            bputs(arn, "\n    HEY CHRISTMAS TREE h: u64 YOU SET US UP 14695981039346656037\n");
            arn_hash_params(arn, p, s);
            arn_read_extras(arn, p, s, 0, s->nextras);
            bputs(arn, "    GET TO THE CHOPPER last_hash HERE IS MY INVITATION h\n");
            if (has_ret) {
                bputs(arn, "    I'LL BE BACK ");
                arn_derive(arn, p, s->ret, "h");
                bputs(arn, "\n");
            }
            bputs(arn, "HASTA LA VISTA, BABY\n\n");

            /* C: the callee (and the callback taker) */
            c_type_p(c, p, s->ret);
            bprintf(c, " %s_%u", cname, g);
            c_params(c, p, s, v, true);
            bputs(c, " {\n    uint64_t h = UINT64_C(0xcbf29ce484222325);\n");
            if (v) bputs(c, "    va_list ap;\n");
            for (i = 0; i < s->nparams; i++) {
                char nm[16];
                snprintf(nm, sizeof nm, "p%u", i);
                bputs(c, "    h = ");
                c_hash(c, p, s->params[i], "h", nm);
                bputs(c, ";\n");
            }
            if (v) {
                bprintf(c, "    va_start(ap, p%u);\n", s->nparams - 1);
                c_read_extras(c, p, s, 0, s->nextras);
                bputs(c, "    va_end(ap);\n");
            }
            bputs(c, "    abi_c_last = h;\n");
            if (has_ret) {
                bputs(c, "    return ");
                c_derive(c, p, s->ret, "h");
                bputs(c, ";\n");
            }
            bputs(c, "}\n");
            if (!v) {
                bprintf(c, "uint64_t c_cb_%u(", g);
                c_type_p(c, p, s->ret);
                bputs(c, " (*cb)");
                c_params(c, p, s, false, false);
                bputs(c, ") {\n    ");
                if (has_ret) {
                    c_type_p(c, p, s->ret);
                    bputs(c, " r = ");
                }
                bputs(c, "cb");
                c_args(c, p, s);
                bputs(c, ";\n    return ");
                if (has_ret) {
                    char *rh = c_result_hash(p, s->ret, "r");
                    bprintf(c, "mix(%s, arn_last_hash())", rh);
                    free(rh);
                } else {
                    bputs(c, "arn_last_hash()");
                }
                bputs(c, ";\n}\n");
            }
            bputs(c, "\n");

            /* ArnoldC run_all: ArnoldC -> C, ArnoldC -> ArnoldC (variadic),
             * through a fn value (variadic), callback */
            {
                int round;
                for (round = 0; round < (v ? 3 : 1); round++) {
                    const char *callee = round == 0 ? cname : round == 1 ? aname : "fp";
                    char local[32], callee_name[32];
                    snprintf(local, sizeof local, "r%u_%d", g, round);
                    if (round == 2) {
                        bool via_c = (g & 1) == 0;
                        bprintf(&run, "    HEY CHRISTMAS TREE fp%u: ", g);
                        arn_fn_type(&run, s, true);
                        bprintf(&run, " YOU SET US UP %s_%u\n", via_c ? cname : aname, g);
                        snprintf(callee_name, sizeof callee_name, "fp%u", g);
                        callee = via_c ? cname : aname;
                    } else {
                        snprintf(callee_name, sizeof callee_name, "%s_%u", callee, g);
                    }
                    if (has_ret) {
                        bprintf(&run, "    HEY CHRISTMAS TREE %s: ", local);
                        arn_type(&run, s->ret);
                        bprintf(&run, " YOU SET US UP %s", callee_name);
                    } else {
                        bprintf(&run, "    DO IT NOW %s", callee_name);
                    }
                    arn_args(&run, p, s);
                    bputs(&run, "\n");
                    snprintf(lbl, sizeof lbl, "%s args", round == 0 ? "a2c" : round == 1 ? "a2a" : "fn value");
                    arn_check(&run, g, lbl, strcmp(callee, cname) == 0 ? "abi_c_last" : "last_hash", s->h);
                    checks++;
                    if (has_ret) {
                        char *rh = arn_result_hash(p, s->ret, local);
                        snprintf(lbl, sizeof lbl, "%s result", round == 0 ? "a2c" : round == 1 ? "a2a" : "fn value");
                        arn_check(&run, g, lbl, rh, s->rh);
                        free(rh);
                        checks++;
                    }
                }
                if (!v) {
                    char got[64];
                    snprintf(got, sizeof got, "c_cb_%u(f_%u)", g, g);
                    arn_check(&run, g, "callback", got, has_ret ? mix(s->rh, s->h) : s->h);
                    checks++;
                }
            }
            /* C host: C -> ArnoldC through the header */
            bputs(&host, "        ");
            if (has_ret) {
                c_type_p(&host, p, s->ret);
                bputs(&host, " r = ");
            }
            bprintf(&host, "%s_%u", ename, g);
            c_args(&host, p, s);
            bputs(&host, ";\n");
            c_check(&host, g, "c2a args", "arn_last_hash()", s->h);
            checks++;
            if (has_ret) {
                char *rh = c_result_hash(p, s->ret, "r");
                c_check(&host, g, "c2a result", rh, s->rh);
                free(rh);
                checks++;
            }
        } else {
            /* VALIST: fwd_G(n: c_int, ...) */
            bprintf(arn, "I'M A FRIEND OF SARAH CONNOR c_vl_%u(h: u64, ap: c_va_list) GIVE THESE PEOPLE AIR u64\n", g);
            bprintf(arn, "@export(\"arn_fwd_%u\")\nLISTEN TO ME VERY CAREFULLY fwd_%u(n: c_int, ...) GIVE THESE PEOPLE AIR u64\n",
                    g, g);
            bputs(arn, "    HEY CHRISTMAS TREE h: u64 YOU SET US UP 14695981039346656037\n");
            arn_hash_params(arn, p, s);
            arn_read_extras(arn, p, s, 0, s->k_read);
            bprintf(arn, "    HEY CHRISTMAS TREE a: u64 YOU SET US UP c_vl_%u(h, @va_rest())\n", g);
            bprintf(arn, "    HEY CHRISTMAS TREE b: u64 YOU SET US UP c_vl_%u(h, @va_rest())\n", g);
            arn_read_extras(arn, p, s, s->k_read, s->nextras);
            bputs(arn, "    GET TO THE CHOPPER last_hash HERE IS MY INVITATION h\n    I'LL BE BACK a ^ b ^ h\n"
                       "HASTA LA VISTA, BABY\n\n");
            bprintf(c, "uint64_t c_vl_%u(uint64_t h, va_list ap) {\n", g);
            if (s->k_read == s->nextras) bputs(c, "    (void)ap;\n");
            c_read_extras(c, p, s, s->k_read, s->nextras);
            bputs(c, "    return h;\n}\n\n");
            {
                Buf call = {0};
                bprintf(&call, "fwd_%u", g);
                arn_args(&call, p, s);
                arn_check(&run, g, "forward a2a", bstr(&call), s->h);
                bfree(&call);
                arn_check(&run, g, "forward a2a args", "last_hash", s->h);
                checks += 2;
                bprintf(&call, "arn_fwd_%u", g);
                c_args(&call, p, s);
                c_check(&host, g, "forward c2a", bstr(&call), s->h);
                c_check(&host, g, "forward c2a args", "arn_last_hash()", s->h);
                bfree(&call);
                checks += 2;
            }
        }
        bputs(&host, "    }\n");
    }
    bputs(&run, "    I'LL BE BACK fails\nHASTA LA VISTA, BABY\n");
    bput(arn, run.d, run.n);
    bprintf(&host, "    printf(\"abi: %u signatures, %u checks, %%d failures\\n\", fails);\n    return fails != 0;\n}\n",
            p->nsigs, checks);
    bput(c, host.d, host.n);
    bprintf(expected, "abi: %u signatures, %u checks, 0 failures\n", p->nsigs, checks);
    bfree(&run);
    bfree(&host);
}

static void generate(Prog *p, uint64_t seed, unsigned index, unsigned per_prog) {
    Rng r;
    unsigned i;
    memset(p, 0, sizeof *p);
    r.s = seed * UINT64_C(0x9E3779B97F4A7C15) ^ ((uint64_t)index * UINT64_C(0xD1B54A32D192ED03) + 1);
    gen_records(&r, p);
    p->nsigs = per_prog;
    p->sigs = xcalloc(per_prog, sizeof *p->sigs);
    for (i = 0; i < per_prog; i++) gen_sig(&r, p, &p->sigs[i], index * per_prog + i);
}

static void free_prog(Prog *p) {
    unsigned i, j;
    for (i = 0; i < p->nsigs; i++) {
        for (j = 0; j < p->sigs[i].nparams; j++) free_val(p, &p->sigs[i].pvals[j]);
        for (j = 0; j < p->sigs[i].nextras; j++) free_val(p, &p->sigs[i].evals[j]);
    }
    for (i = 0; i < p->nrecs; i++) free(p->recs[i].fields);
    free(p->sigs);
}

/* ------------------------------------------------------------------------ */
/* Harness                                                                  */
/* ------------------------------------------------------------------------ */

typedef struct Harness {
    uint64_t seed;
    unsigned per_prog, start, nprogs, jobs, max_show;
    const char *out_dir, *arnoldc, *x86, *runtime, *redecl, *x86_redecl;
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
        fprintf(stderr, "gen_abi: cannot execute %s: %s\n", argv[0], strerror(errno));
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
        size_t e = i;
        while (e < text->n && text->d[e] != '\n') e++;
        bputs(rep, "    | ");
        bput(rep, text->d + i, e - i);
        bputs(rep, "\n");
        i = e + 1;
        lines++;
    }
}

/* Run one step; false (with a report) unless it exits 0. */
static bool step(const Harness *h, Buf *rep, const char *dir, const char *what, char *const argv[], Buf *out) {
    char *o = pathf("%s/%s.stdout", dir, what), *e = pathf("%s/%s.stderr", dir, what);
    Buf err = {0};
    Proc pr = run_proc(argv, o, e, h->timeout);
    bool ok = pr.ok && pr.status == 0;
    if (out) read_file(o, out);
    read_file(e, &err);
    if (ok && err.d && (strstr(err.d, "E0699") || strstr(err.d, "runtime error:") || strstr(err.d, "Sanitizer")))
        ok = false;
    if (!ok) {
        size_t i;
        bprintf(rep, "%s failed (%s):\n  $", what,
                pr.timed_out ? "timeout" : pr.sig ? "killed by a signal" : "non-zero exit or diagnostics");
        for (i = 0; argv[i]; i++) bprintf(rep, " %s", argv[i]);
        bputs(rep, "\n");
        add_head(rep, "stderr", &err, 30);
        if (out) add_head(rep, "stdout", out, 30);
    }
    bfree(&err);
    free(o);
    free(e);
    return ok;
}

enum { R_PASS = 0, R_FAIL = 1 };

static int run_one(const Harness *h, unsigned index) {
    Prog p;
    Buf arn = {0}, c = {0}, exp = {0}, rep = {0}, out = {0};
    char *dir = pathf("%s/p%06u", h->out_dir, index);
    char *arn_path = pathf("%s/abi.arnoldc", dir), *c_path = pathf("%s/host.c", dir);
    char *exp_path = pathf("%s/expected.out", dir), *obj = pathf("%s/abi.o", dir), *kept = pathf("%s/abi.o.c", dir);
    char *hdr = pathf("%s/abi.h", dir), *hdr_arg = pathf("--emit-header=%s", hdr), *prog = pathf("%s/prog", dir);
    char *inc = pathf("-I%s", dir), *res = pathf("%s/result", dir);
    const char *san = getenv("ARNOLDC_SANITIZE");
    char *san_flag = san && *san ? pathf("-fsanitize=%s", san) : NULL;
    Argv a = {0};
    bool ok = true;

    generate(&p, h->seed, index, h->per_prog);
    write_program(&p, &arn, &c, &exp, index);
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) die("cannot create %s: %s", dir, strerror(errno));
    if (!write_file(arn_path, &arn) || !write_file(c_path, &c) || !write_file(exp_path, &exp))
        die("cannot write into %s", dir);

    if (h->arnoldc) {
        a.n = 0;
        arg(&a, h->arnoldc);
        arg(&a, arn_path);
        arg(&a, "-c");
        arg(&a, "-o");
        arg(&a, obj);
        arg(&a, hdr_arg);
        arg(&a, "--keep-c");
        ok = step(h, &rep, dir, "arnoldc", a.v, NULL);
        if (ok && h->strict_c) {
            args_cc(h, &a);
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
            ok = step(h, &rep, dir, "strict-c", a.v, NULL);
        }
        if (ok) {
            args_cc(h, &a);
            arg(&a, "-std=c11");
            arg(&a, "-Wall");
            arg(&a, "-Wextra");
            arg(&a, "-Wpedantic");
            arg(&a, "-Werror");
            arg(&a, "-fsyntax-only");
            arg(&a, "-x");
            arg(&a, "c");
            arg(&a, hdr);
            ok = step(h, &rep, dir, "header", a.v, NULL);
        }
        if (ok) {
            args_cc(h, &a);
            arg(&a, "-std=c11");
            arg(&a, "-Wall");
            arg(&a, "-Wextra");
            arg(&a, "-Wpedantic");
            arg(&a, "-Werror");
            if (san_flag) arg(&a, san_flag);
            arg(&a, inc);
            arg(&a, c_path);
            arg(&a, obj);
            arg(&a, h->runtime);
            arg(&a, "-lm");
            arg(&a, "-o");
            arg(&a, prog);
            ok = step(h, &rep, dir, "host", a.v, NULL);
        }
        if (ok) {
            a.n = 0;
            arg(&a, prog);
            ok = step(h, &rep, dir, "run", a.v, &out);
            if (!ok) {
                /* step() reported it */
            } else if (out.n != exp.n || memcmp(out.d, exp.d, exp.n) != 0) {
                bputs(&rep, "output differs:\n");
                add_head(&rep, "expected", &exp, 5);
                add_head(&rep, "actual", &out, 40);
                ok = false;
            }
        }
        if (ok && h->x86) {
            a.n = 0;
            arg(&a, h->x86);
            arg(&a, "-target");
            arg(&a, "x86_64-linux-gnu");
            arg(&a, "-std=c11");
            arg(&a, "-Wall");
            arg(&a, "-Wextra");
            arg(&a, "-Wpedantic");
            arg(&a, "-Werror");
            if (h->x86_redecl) arg(&a, h->x86_redecl);
            arg(&a, "-fsyntax-only");
            arg(&a, kept);
            ok = step(h, &rep, dir, "x86-64-linux-arnoldc", a.v, NULL);
            if (ok) {
                a.n = 0;
                arg(&a, h->x86);
                arg(&a, "-target");
                arg(&a, "x86_64-apple-macos11");
                arg(&a, "-std=c11");
                arg(&a, "-Wall");
                arg(&a, "-Wextra");
                arg(&a, "-Wpedantic");
                arg(&a, "-Werror");
                arg(&a, "-fsyntax-only");
                arg(&a, inc);
                arg(&a, c_path);
                ok = step(h, &rep, dir, "x86-64-macos-host", a.v, NULL);
            }
            if (ok) {
                a.n = 0;
                arg(&a, h->x86);
                arg(&a, "-target");
                arg(&a, "x86_64-linux-gnu");
                arg(&a, "-std=c11");
                arg(&a, "-Wall");
                arg(&a, "-Wextra");
                arg(&a, "-Wpedantic");
                arg(&a, "-Werror");
                arg(&a, "-fsyntax-only");
                arg(&a, "-x");
                arg(&a, "c");
                arg(&a, hdr);
                ok = step(h, &rep, dir, "x86-64-linux-header", a.v, NULL);
            }
        }
    }
    {
        Buf rb = {0};
        bprintf(&rb, "%s %u\n%s", ok ? "PASS" : "FAIL", p.nsigs, rep.d ? rep.d : "");
        write_file(res, &rb);
        bfree(&rb);
    }
    free_prog(&p);
    bfree(&arn);
    bfree(&c);
    bfree(&exp);
    bfree(&rep);
    bfree(&out);
    return ok ? R_PASS : R_FAIL;
}

/* The builtin-redeclaration flag of a compiler family (§4.10), from
 * `CC --version`; NULL when unknown. */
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
    fputs("usage: gen_abi --seed S --count N --out DIR [--per-prog K] [--start I]\n"
          "               [--arnoldc PATH] [--cc CC] [--x86 CLANG] [--jobs J] [--strict-c]\n"
          "               [--timeout SECS] [--max-show M] [--quiet]\n"
          "  N random signatures, K per program (default 50); see the header of\n"
          "  tests/gen/gen_abi.c. Without --arnoldc the programs are only written.\n",
          f);
}

int main(int argc, char **argv) {
    Harness h;
    unsigned long count = 200;
    const char *cc = "cc";
    unsigned *status;
    pid_t *pids;
    unsigned next, running = 0, done = 0, npass = 0, nfail = 0, shown = 0;
    unsigned long nsigs = 0;
    time_t t0 = time(NULL);
    int i;
    memset(&h, 0, sizeof h);
    h.seed = 1;
    h.per_prog = 50;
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
    if (h.per_prog == 0 || h.per_prog > 2000 || h.jobs == 0 || h.timeout <= 0)
        die("--per-prog (1..2000), --jobs and --timeout must be positive");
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
    if (h.arnoldc) {
        Argv a = {0};
        Buf out = {0}, rep = {0};
        arg(&a, h.arnoldc);
        arg(&a, "--print-runtime");
        if (!step(&h, &rep, h.out_dir, "print-runtime", a.v, &out)) die("arnoldc --print-runtime failed:\n%s", rep.d);
        while (out.n && (out.d[out.n - 1] == '\n' || out.d[out.n - 1] == '\r')) out.d[--out.n] = '\0';
        if (!out.n || access(out.d, R_OK) != 0) die("arnoldc --print-runtime printed `%s`, not a readable file", out.d);
        h.runtime = xstrdup(out.d);
        h.redecl = redecl_flag(h.cc, h.ncc, h.out_dir);
        if (h.x86) {
            char *x[1];
            x[0] = (char *)h.x86;
            h.x86_redecl = redecl_flag(x, 1, h.out_dir);
        }
        bfree(&out);
        bfree(&rep);
        free(a.v);
    }
    status = xcalloc(h.nprogs, sizeof *status);
    pids = xcalloc(h.nprogs, sizeof *pids);
    if (!h.quiet)
        printf("gen-abi: %u programs x %u signatures (seed %" PRIu64 ", %u jobs)%s%s\n", h.nprogs, h.per_prog, h.seed,
               h.jobs, h.arnoldc ? "" : " - writing the programs only (no --arnoldc)",
               h.x86 ? ", x86-64 compile-only checks" : "");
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
            if (sp) nsigs += strtoul(sp + 1, NULL, 10);
        }
        if (status[next] == R_PASS) {
            npass++;
        } else {
            nfail++;
            if (shown < h.max_show) {
                const char *nl = r.d ? strchr(r.d, '\n') : NULL;
                printf("---- %s p%06u (%s/p%06u)\n%s", status[next] == 99u ? "CRASH (worker)" : "FAIL",
                       h.start + next, h.out_dir, h.start + next, nl ? nl + 1 : "(no report)\n");
                shown++;
            }
        }
        bfree(&r);
        free(res);
    }
    printf("gen-abi: %s: %lu signatures in %u programs (seed %" PRIu64 "): %u passed, %u failed, %ld s\n",
           nfail ? "FAIL" : "PASS", nsigs, h.nprogs, h.seed, npass, nfail, (long)(time(NULL) - t0));
    if (!h.arnoldc) printf("gen-abi: no --arnoldc given: the programs were written, nothing was checked\n");
    free(status);
    free(pids);
    free(h.cc[0]);
    free(h.cc);
    return nfail ? 1 : 0;
}
