/* gen_bench.c - the M9 performance gate (decision (g), `make bench`): its
 * input, a deterministic, realistic ArnoldC 2 program of about N lines,
 * and the timing helper that measures the compiler on it.
 *
 * Usage: gen_bench [--seed S] [--lines N] [--modules M] --out DIR
 *        gen_bench --time [--runs R] [--limit SECONDS] -- COMMAND [ARG...]
 *
 * --time runs COMMAND R times (default 5; stdin /dev/null, stdout and
 * stderr inherited), wall clock (CLOCK_MONOTONIC) around fork / exec /
 * waitpid, prints every run and the best, and exits 1 when a run fails
 * (exit status not 0, or a signal) or when the best run took more than
 * --limit seconds (default: no limit), 0 otherwise.
 *
 * Writes DIR/bench.arnoldc (the root: IT'S SHOWTIME, which imports every
 * module and prints a checksum and "bench ok") and DIR/bench_m0.arnoldc ..
 * bench_m<M-1>.arnoldc, and prints the total number of lines written. The
 * same seed and sizes give byte-identical files.
 *
 * Every module declares an enum, a record (with a pointer to itself), a
 * union, a function type, globals (one an array), a constant and three
 * small operator functions used as fn values; then functions
 * `w<n>(depth: i32, seed: i64, xs: []i32) i64` whose bodies are random
 * sequences of statement templates: for-in and counting loops, if /
 * else-if chains, switches over integers and over the enum, a while loop
 * with GET OUT, record field and pointer updates, union punning, float
 * arithmetic, string literals and slices, ternaries, fn values, TRUST ME,
 * defers (in the body and in loops), and calls - to an earlier function of
 * the same module and (module k > 0) to one of module k-1 through its
 * qualifier, guarded by `depth > 0` with depth - 1, so a top-level call
 * runs at most 7 bodies and the call graph has no cycle. Operators are
 * written as phrases or symbols at random, like real code. Each module
 * ends with `run_all(xs)`, which calls each of its functions once (depth
 * 2); the program runs in well under a second and exits 0.
 *
 * Only C11 and the C library: built by the Makefile like the other
 * generators (mk/m9-tests.mk [P1]).
 */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct Rng {
    uint64_t s;
} Rng;

static uint64_t rnd(Rng *r) {
    /* splitmix64 */
    uint64_t z = (r->s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static unsigned pick(Rng *r, unsigned n) { return n ? (unsigned)(rnd(r) % n) : 0; }

typedef struct Out {
    FILE *f;
    unsigned long lines;
} Out;

static void line(Out *o, int indent, const char *fmt, ...) {
    va_list ap;
    int i;
    for (i = 0; i < indent; i++) fputs("    ", o->f);
    va_start(ap, fmt);
    vfprintf(o->f, fmt, ap);
    va_end(ap);
    fputc('\n', o->f);
    o->lines++;
}

/* ---- vocabulary ------------------------------------------------------------------ */

static const char *const KIND_MEMBERS[] = {"ALPHA", "BETA", "GAMMA", "DELTA", "OMEGA", "CHILL"};
#define NKIND (sizeof KIND_MEMBERS / sizeof KIND_MEMBERS[0])

static const char *const QUOTES[] = {
    "I'll be back",
    "Hasta la vista, baby",
    "Get to the chopper!",
    "Come with me if you want to live",
    "It's not a tumor!",
    "Consider that a divorce",
    "Stick around, Bennett",
    "You're fired, Sully",
    "Dillon, you son of a bitch!",
    "I need your clothes, your boots and your motorcycle",
    "Talk to the hand, Skynet",
    "Do it now! Do it now!",
};
#define NQUOTES (sizeof QUOTES / sizeof QUOTES[0])

/* binary operators on i64 operands: phrase and symbol spellings */
static const char *const ARITH_PHRASE[] = {"GET UP", "GET DOWN", "YOU'RE FIRED", "ONLY THEIR MOTHER CAN TELL THEM APART",
                                           "COOL PARTY", "THEY WERE ALL BAD"};
static const char *const ARITH_SYMBOL[] = {"+", "-", "*", "^", "|", "&"};
#define NARITH (sizeof ARITH_SYMBOL / sizeof ARITH_SYMBOL[0])

static const char *arith(Rng *r) {
    unsigned k = pick(r, NARITH);
    return pick(r, 2) ? ARITH_PHRASE[k] : ARITH_SYMBOL[k];
}
static const char *gt(Rng *r) { return pick(r, 2) ? "LET OFF SOME STEAM BENNET" : ">"; }
static const char *lt(Rng *r) { return pick(r, 2) ? "YOU HIT LIKE A VEGETARIAN" : "<"; }
static const char *eq(Rng *r) { return pick(r, 2) ? "YOU ARE NOT YOU YOU ARE ME" : "=="; }
static const char *mod(Rng *r) { return pick(r, 2) ? "I LET HIM GO" : "%"; }
static const char *plus(Rng *r) { return pick(r, 2) ? "GET UP" : "+"; }
static const char *minus(Rng *r) { return pick(r, 2) ? "GET DOWN" : "-"; }
static const char *addr(Rng *r) { return pick(r, 2) ? "SARAH CONNOR " : "&"; }

/* ---- statements ------------------------------------------------------------------ */

/* One simple statement over the function's locals (acc i64, r Rec, b Bits,
 * buf [8]i32, s str, op Op, q *Rec, n i32) and the module's globals. */
static void simple(Out *o, Rng *r, int ind) {
    switch (pick(r, 13)) {
    case 0: line(o, ind, "GET TO THE CHOPPER acc GET UP %u", 1 + pick(r, 99)); break;
    case 1: line(o, ind, "GET TO THE CHOPPER acc HERE IS MY INVITATION acc %s %u", arith(r), 1 + pick(r, 999)); break;
    case 2: line(o, ind, "GET TO THE CHOPPER r.weight GET UP (acc %s %u)", arith(r), 1 + pick(r, 50)); break;
    case 3:
        line(o, ind, "GET TO THE CHOPPER buf[%u] HERE IS MY INVITATION buf[%u] %s %u", pick(r, 8), pick(r, 8), plus(r),
             1 + pick(r, 9));
        break;
    case 4:
        line(o, ind, "GET TO THE CHOPPER r.score HERE IS MY INVITATION r.score * 0.5 %s %u.%u", plus(r), pick(r, 10),
             pick(r, 100));
        break;
    case 5: line(o, ind, "GET TO THE CHOPPER b.u HERE IS MY INVITATION b.u ^ %u", 1 + pick(r, 65535)); break;
    case 6: line(o, ind, "GET TO THE CHOPPER acc GET UP I'M A COP YOU IDIOT(i64, s.len)"); break;
    case 7:
        line(o, ind, "GET TO THE CHOPPER q.weight GET UP (IF IT BLEEDS acc %s %u WE CAN KILL IT %u BULLSHIT %u)", gt(r),
             pick(r, 5000), 1 + pick(r, 9), 1 + pick(r, 9));
        break;
    case 8: line(o, ind, "GET TO THE CHOPPER acc GET UP table[%u]", pick(r, 16)); break;
    case 9: line(o, ind, "GET TO THE CHOPPER counter GET UP 1"); break;
    case 10: line(o, ind, "GET TO THE CHOPPER q.id GET UP %u", 1 + pick(r, 7)); break;
    case 11: line(o, ind, "GET TO THE CHOPPER acc HERE IS MY INVITATION op(acc, %u)", 1 + pick(r, 30)); break;
    default:
        line(o, ind, "GET TO THE CHOPPER acc GET UP I'M A COP YOU IDIOT(i64, s[0:%u].len)", 1 + pick(r, 10));
        break;
    }
}

static void simples(Out *o, Rng *r, int ind, unsigned lo, unsigned hi) {
    unsigned k, n = lo + pick(r, hi - lo + 1);
    for (k = 0; k < n; k++) simple(o, r, ind);
}

typedef struct FnCtx {
    unsigned module;  /* this module's index */
    unsigned index;   /* this function's index */
    unsigned prev_count; /* functions of module - 1 (0 for module 0) */
    unsigned calls;   /* call templates used so far (at most 2) */
} FnCtx;

static void tmpl(Out *o, Rng *r, FnCtx *fc) {
    unsigned k, n;
    switch (pick(r, 14)) {
    case 0: /* for-in */
        line(o, 1, "TWO WEEKS x IN xs");
        line(o, 2, "GET TO THE CHOPPER acc GET UP I'M A COP YOU IDIOT(i64, x) %s %u", pick(r, 2) ? "YOU'RE FIRED" : "*",
             1 + pick(r, 9));
        simples(o, r, 2, 0, 2);
        line(o, 1, "CHILL");
        break;
    case 1: /* counting loop with an if chain */
        line(o, 1, "TWO WEEKS i: i32 FROM 0 UNTIL %u", 2 + pick(r, 7));
        line(o, 2, "BECAUSE I'M GOING TO SAY PLEASE i %s 2 %s 0", mod(r), eq(r));
        line(o, 3, "GET TO THE CHOPPER acc HERE IS MY INVITATION acc ONLY THEIR MOTHER CAN TELL THEM APART "
                   "I'M A COP YOU IDIOT(i64, i)");
        line(o, 2, "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE i %s %u", gt(r), 1 + pick(r, 4));
        line(o, 3, "GET TO THE CHOPPER buf[i %s 8] HERE IS MY INVITATION buf[i %s 8] %s 1", mod(r), mod(r), plus(r));
        line(o, 2, "BULLSHIT");
        simples(o, r, 3, 1, 2);
        line(o, 2, "YOU HAVE NO RESPECT FOR LOGIC");
        line(o, 1, "CHILL");
        break;
    case 2: /* integer switch */
        line(o, 1, "WHO IS YOUR DADDY AND WHAT DOES HE DO seed %s %u", mod(r), 3 + pick(r, 5));
        n = 1 + pick(r, 3);
        for (k = 0; k < n; k++) {
            if (k == 0 && pick(r, 2)) line(o, 1, "MY DAD IS %u, %u", k * 2, k * 2 + 1);
            else line(o, 1, "MY DAD IS %u", k * 2);
            simples(o, r, 2, 1, 2);
        }
        line(o, 1, "YOU LACK DISCIPLINE");
        simples(o, r, 2, 1, 1);
        line(o, 1, "STOP WHINING");
        break;
    case 3: /* enum switch */
        line(o, 1, "WHO IS YOUR DADDY AND WHAT DOES HE DO r.kind");
        n = 1 + pick(r, 3);
        for (k = 0; k < n; k++) {
            line(o, 1, "MY DAD IS Kind.%s", KIND_MEMBERS[k]);
            line(o, 2, "GET TO THE CHOPPER r.kind HERE IS MY INVITATION Kind.%s", KIND_MEMBERS[pick(r, NKIND)]);
            simples(o, r, 2, 0, 1);
        }
        line(o, 1, "YOU LACK DISCIPLINE");
        line(o, 2, "GET TO THE CHOPPER r.kind HERE IS MY INVITATION Kind.%s", KIND_MEMBERS[pick(r, NKIND)]);
        line(o, 1, "STOP WHINING");
        break;
    case 4: /* while with GET OUT */
        line(o, 1, "GET TO THE CHOPPER n HERE IS MY INVITATION 0");
        line(o, 1, "STICK AROUND n %s %u", lt(r), 3 + pick(r, 5));
        line(o, 2, "IT'S TURBO TIME n");
        simples(o, r, 2, 0, 2);
        line(o, 2, "BECAUSE I'M GOING TO SAY PLEASE n %s %u", eq(r), 2 + pick(r, 3));
        line(o, 3, "GET OUT");
        line(o, 2, "YOU HAVE NO RESPECT FOR LOGIC");
        line(o, 1, "CHILL");
        break;
    case 5: /* if / else-if / else on acc */
        line(o, 1, "BECAUSE I'M GOING TO SAY PLEASE acc %s %u KNOCK KNOCK depth %s 0", gt(r), pick(r, 100000), gt(r));
        simples(o, r, 2, 1, 2);
        line(o, 1, "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE acc %s %u", lt(r), pick(r, 1000));
        simples(o, r, 2, 1, 2);
        line(o, 1, "BULLSHIT");
        simples(o, r, 2, 1, 1);
        line(o, 1, "YOU HAVE NO RESPECT FOR LOGIC");
        break;
    case 6: /* a call to an earlier function of the module or of module - 1 */
        if (fc->calls >= 2 || (fc->index == 0 && fc->prev_count == 0)) {
            simples(o, r, 1, 1, 2);
            break;
        }
        fc->calls++;
        line(o, 1, "BECAUSE I'M GOING TO SAY PLEASE depth %s 0", gt(r));
        if (fc->prev_count && (fc->index == 0 || pick(r, 2)))
            line(o, 2, "GET TO THE CHOPPER acc GET UP bench_m%u.w%u(depth %s 1, acc %s %u, xs)", fc->module - 1,
                 pick(r, fc->prev_count), minus(r), mod(r), 100 + pick(r, 900));
        else
            line(o, 2, "GET TO THE CHOPPER acc GET UP w%u(depth %s 1, acc %s %u, buf[0:%u])", pick(r, fc->index), minus(r),
                 mod(r), 100 + pick(r, 900), 1 + pick(r, 8));
        line(o, 1, "YOU HAVE NO RESPECT FOR LOGIC");
        break;
    case 7: /* union punning and floats */
        line(o, 1, "GET TO THE CHOPPER b.f HERE IS MY INVITATION r.score %s %u.5", plus(r), pick(r, 10));
        line(o, 1, "GET TO THE CHOPPER acc GET UP I'M A COP YOU IDIOT(i64, b.u %s %u)", mod(r), 100 + pick(r, 10000));
        break;
    case 8: /* strings */
        line(o, 1, "GET TO THE CHOPPER s HERE IS MY INVITATION \"%s\"", QUOTES[pick(r, NQUOTES)]);
        line(o, 1, "GET TO THE CHOPPER acc GET UP I'M A COP YOU IDIOT(i64, s[%u:%u].len %s s.len)", pick(r, 3),
             3 + pick(r, 7), plus(r));
        break;
    case 9: /* assertion */
        line(o, 1, "TRUST ME xs.len %s 100000, \"%s\"", lt(r), QUOTES[pick(r, NQUOTES)]);
        break;
    case 10: /* fn values */
        line(o, 1, "GET TO THE CHOPPER op HERE IS MY INVITATION %s", pick(r, 3) == 0 ? "add" : pick(r, 2) ? "sub" : "mix");
        line(o, 1, "GET TO THE CHOPPER acc HERE IS MY INVITATION op(acc, %u)", 1 + pick(r, 100));
        break;
    case 11: /* a defer in a loop body */
        line(o, 1, "TWO WEEKS j: i32 FROM 0 UNTIL %u", 1 + pick(r, 3));
        line(o, 2, "REMEMBER WHEN I SAID I'D KILL YOU LAST GET TO THE CHOPPER counter GET UP 1");
        simples(o, r, 2, 1, 2);
        line(o, 1, "CHILL");
        break;
    case 12: /* pointer to a record */
        line(o, 1, "GET TO THE CHOPPER q HERE IS MY INVITATION %sr", addr(r));
        line(o, 1, "GET TO THE CHOPPER q.weight HERE IS MY INVITATION q.weight %s %u", arith(r), 1 + pick(r, 77));
        break;
    default:
        simples(o, r, 1, 2, 4);
        break;
    }
}

static void gen_function(Out *o, Rng *r, FnCtx *fc, unsigned ntmpl) {
    unsigned k;
    line(o, 0, "");
    line(o, 0, "LISTEN TO ME VERY CAREFULLY w%u(depth: i32, seed: i64, xs: []i32) GIVE THESE PEOPLE AIR i64",
         fc->index);
    line(o, 1, "HEY CHRISTMAS TREE acc: i64 YOU SET US UP seed");
    line(o, 1, "HEY CHRISTMAS TREE r: Rec YOU SET US UP Rec{id: depth, weight: seed, name: \"%s\", kind: Kind.%s}",
         QUOTES[pick(r, NQUOTES)], KIND_MEMBERS[pick(r, NKIND)]);
    line(o, 1, "HEY CHRISTMAS TREE b: Bits");
    line(o, 1, "HEY CHRISTMAS TREE buf: [8]i32 YOU SET US UP {%u, %u, %u, %u, %u, %u, %u, %u}", pick(r, 50), pick(r, 50),
         pick(r, 50), pick(r, 50), pick(r, 50), pick(r, 50), pick(r, 50), pick(r, 50));
    line(o, 1, "HEY CHRISTMAS TREE s: str YOU SET US UP \"%s\"", QUOTES[pick(r, NQUOTES)]);
    line(o, 1, "HEY CHRISTMAS TREE op: Op YOU SET US UP %s", pick(r, 2) ? "add" : "mix");
    line(o, 1, "HEY CHRISTMAS TREE q: *Rec YOU SET US UP %sr", addr(r));
    line(o, 1, "HEY CHRISTMAS TREE n: i32");
    if (pick(r, 2)) line(o, 1, "REMEMBER WHEN I SAID I'D KILL YOU LAST GET TO THE CHOPPER counter GET UP 1");
    for (k = 0; k < ntmpl; k++) tmpl(o, r, fc);
    line(o, 1, "I'LL BE BACK op(acc %s r.weight, I'M A COP YOU IDIOT(i64, s.len)) %s I'M A COP YOU IDIOT(i64, r.score) %s "
               "I'M A COP YOU IDIOT(i64, buf[n %s 8]) %s I'M A COP YOU IDIOT(i64, b.u %s 7) %s q.weight",
         plus(r), plus(r), plus(r), mod(r), plus(r), mod(r), plus(r));
    line(o, 0, "HASTA LA VISTA, BABY");
}

/* One module; returns its number of functions. `budget`: lines to reach. */
static unsigned gen_module(Out *o, Rng *r, unsigned m, unsigned prev_count, unsigned long budget, unsigned seed,
                           unsigned long total) {
    unsigned k, nfunc = 0;
    line(o, 0, "// bench_m%u.arnoldc - generated by tests/gen/gen_bench.c --seed %u --lines %lu (module %u)", m, seed,
         total, m);
    if (m > 0) line(o, 0, "COME WITH ME IF YOU WANT TO LIVE \"bench_m%u\"", m - 1);
    line(o, 0, "");
    line(o, 0, "CRUSH YOUR ENEMIES Kind: u8");
    for (k = 0; k < NKIND; k++) line(o, 1, "%s", KIND_MEMBERS[k]);
    line(o, 0, "HEAR THE LAMENTATION OF THEIR WOMEN");
    line(o, 0, "");
    line(o, 0, "I'M A CYBERNETIC ORGANISM Rec");
    line(o, 1, "HEY CHRISTMAS TREE id: i32");
    line(o, 1, "HEY CHRISTMAS TREE weight: i64");
    line(o, 1, "HEY CHRISTMAS TREE name: str");
    line(o, 1, "HEY CHRISTMAS TREE kind: Kind");
    line(o, 1, "HEY CHRISTMAS TREE score: f64");
    line(o, 1, "HEY CHRISTMAS TREE next: *Rec");
    line(o, 0, "LIVING TISSUE OVER A METAL ENDOSKELETON");
    line(o, 0, "");
    line(o, 0, "WE'RE TWINS Bits");
    line(o, 1, "HEY CHRISTMAS TREE f: f64");
    line(o, 1, "HEY CHRISTMAS TREE u: u64");
    line(o, 0, "WE'RE BASICALLY THE SAME");
    line(o, 0, "");
    line(o, 0, "IF I'M NOT ME THEN WHO THE HELL AM I Op: fn(i64, i64) i64");
    line(o, 0, "");
    line(o, 0, "HEY CHRISTMAS TREE counter: i64 YOU SET US UP 0");
    line(o, 0, "HEY CHRISTMAS TREE table: [16]i32 YOU SET US UP {%u, %u, %u, %u, %u, %u, %u, %u, %u, %u, %u, %u, %u, %u, %u, %u}",
         pick(r, 100), pick(r, 100), pick(r, 100), pick(r, 100), pick(r, 100), pick(r, 100), pick(r, 100), pick(r, 100),
         pick(r, 100), pick(r, 100), pick(r, 100), pick(r, 100), pick(r, 100), pick(r, 100), pick(r, 100), pick(r, 100));
    line(o, 0, "IT CAN'T BE BARGAINED WITH SCALE: i64 YOU SET US UP %u", 2 + pick(r, 9));
    line(o, 0, "");
    line(o, 0, "LISTEN TO ME VERY CAREFULLY add(a: i64, b: i64) GIVE THESE PEOPLE AIR i64");
    line(o, 1, "I'LL BE BACK a GET UP b");
    line(o, 0, "HASTA LA VISTA, BABY");
    line(o, 0, "");
    line(o, 0, "LISTEN TO ME VERY CAREFULLY sub(a: i64, b: i64) GIVE THESE PEOPLE AIR i64");
    line(o, 1, "I'LL BE BACK a - b");
    line(o, 0, "HASTA LA VISTA, BABY");
    line(o, 0, "");
    line(o, 0, "LISTEN TO ME VERY CAREFULLY mix(a: i64, b: i64) GIVE THESE PEOPLE AIR i64");
    line(o, 1, "I'LL BE BACK (a YOU'RE FIRED SCALE) ONLY THEIR MOTHER CAN TELL THEM APART (b WHAT A HOTHEAD 3)");
    line(o, 0, "HASTA LA VISTA, BABY");
    /* functions until the module (with its run_all) reaches the budget */
    while (o->lines + nfunc + 8 < budget) {
        FnCtx fc;
        fc.module = m;
        fc.index = nfunc;
        fc.prev_count = prev_count;
        fc.calls = 0;
        gen_function(o, r, &fc, 3 + pick(r, 8));
        nfunc++;
    }
    line(o, 0, "");
    line(o, 0, "LISTEN TO ME VERY CAREFULLY run_all(xs: []i32) GIVE THESE PEOPLE AIR i64");
    line(o, 1, "HEY CHRISTMAS TREE total: i64");
    for (k = 0; k < nfunc; k++) line(o, 1, "GET TO THE CHOPPER total GET UP w%u(2, %u, xs)", k, k);
    line(o, 1, "I'LL BE BACK total GET UP counter");
    line(o, 0, "HASTA LA VISTA, BABY");
    return nfunc;
}

static FILE *open_out(const char *dir, const char *name) {
    char path[4096];
    FILE *f;
    if ((size_t)snprintf(path, sizeof path, "%s/%s", dir, name) >= sizeof path) {
        fprintf(stderr, "gen_bench: path too long\n");
        exit(2);
    }
    f = fopen(path, "w");
    if (!f) {
        fprintf(stderr, "gen_bench: cannot write %s: %s\n", path, strerror(errno));
        exit(2);
    }
    return f;
}

static void close_out(Out *o) {
    if (ferror(o->f) || fclose(o->f) != 0) {
        fprintf(stderr, "gen_bench: write error\n");
        exit(2);
    }
}

static unsigned long arg_num(const char *s, const char *what) {
    char *end;
    unsigned long v;
    errno = 0;
    v = strtoul(s, &end, 10);
    if (errno || *end || end == s) {
        fprintf(stderr, "gen_bench: bad %s `%s`\n", what, s);
        exit(2);
    }
    return v;
}

/* ---- --time: the timing helper ------------------------------------------------- */

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static int time_main(int argc, char **argv) {
    unsigned long runs = 5, k;
    double limit = -1, best = -1;
    int i;
    for (i = 2; i < argc && strcmp(argv[i], "--") != 0; i++) {
        if (strcmp(argv[i], "--runs") == 0 && i + 1 < argc) runs = arg_num(argv[++i], "run count");
        else if (strcmp(argv[i], "--limit") == 0 && i + 1 < argc) {
            char *end;
            limit = strtod(argv[++i], &end);
            if (*end || end == argv[i] || limit <= 0) {
                fprintf(stderr, "gen_bench: bad limit `%s`\n", argv[i]);
                return 2;
            }
        } else {
            fprintf(stderr, "usage: gen_bench --time [--runs R] [--limit SECONDS] -- COMMAND [ARG...]\n");
            return 2;
        }
    }
    if (i + 1 >= argc || runs < 1) {
        fprintf(stderr, "usage: gen_bench --time [--runs R] [--limit SECONDS] -- COMMAND [ARG...]\n");
        return 2;
    }
    argv += i + 1;
    for (k = 0; k < runs; k++) {
        double t0 = now_s(), dt;
        int st;
        pid_t pid = fork();
        if (pid < 0) {
            fprintf(stderr, "gen_bench: fork: %s\n", strerror(errno));
            return 2;
        }
        if (pid == 0) {
            int fd = open("/dev/null", O_RDONLY);
            if (fd >= 0) dup2(fd, 0);
            execvp(argv[0], argv);
            fprintf(stderr, "gen_bench: cannot run %s: %s\n", argv[0], strerror(errno));
            _exit(127);
        }
        while (waitpid(pid, &st, 0) < 0) {
            if (errno != EINTR) {
                fprintf(stderr, "gen_bench: waitpid: %s\n", strerror(errno));
                return 2;
            }
        }
        dt = now_s() - t0;
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            fprintf(stderr, "gen_bench: run %lu of %s failed (%s %d)\n", k + 1, argv[0],
                    WIFEXITED(st) ? "exit status" : "signal", WIFEXITED(st) ? WEXITSTATUS(st) : WTERMSIG(st));
            return 1;
        }
        printf("bench: run %lu: %.3f s\n", k + 1, dt);
        if (best < 0 || dt < best) best = dt;
    }
    printf("bench: best of %lu: %.3f s", runs, best);
    if (limit > 0) printf(" (limit %.3f s)", limit);
    printf("\n");
    fflush(stdout);
    if (limit > 0 && best > limit) {
        fprintf(stderr, "bench: FAIL: the best run took %.3f s, over the limit of %.3f s (BENCH_LIMIT)\n", best, limit);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    unsigned long lines = 100000, modules = 5, seed = 1, total = 0, per;
    const char *dir = NULL;
    unsigned prev = 0, m;
    int i;
    Out root;
    if (argc > 1 && strcmp(argv[1], "--time") == 0) return time_main(argc, argv);
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) seed = arg_num(argv[++i], "seed");
        else if (strcmp(argv[i], "--lines") == 0 && i + 1 < argc) lines = arg_num(argv[++i], "line count");
        else if (strcmp(argv[i], "--modules") == 0 && i + 1 < argc) modules = arg_num(argv[++i], "module count");
        else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) dir = argv[++i];
        else {
            fprintf(stderr, "usage: gen_bench [--seed S] [--lines N] [--modules M] --out DIR\n");
            return 2;
        }
    }
    if (!dir || modules < 1 || modules > 100 || lines < 1000) {
        fprintf(stderr, "usage: gen_bench [--seed S] [--lines N>=1000] [--modules 1..100] --out DIR\n");
        return 2;
    }
    per = (lines - 20) / modules + 1;
    for (m = 0; m < modules; m++) {
        Rng r;
        char name[64];
        Out o;
        r.s = (uint64_t)seed * 0x100000001B3ull + m;
        snprintf(name, sizeof name, "bench_m%u.arnoldc", m);
        o.f = open_out(dir, name);
        o.lines = 0;
        prev = gen_module(&o, &r, m, prev, per, (unsigned)seed, lines);
        total += o.lines;
        close_out(&o);
    }
    root.f = open_out(dir, "bench.arnoldc");
    root.lines = 0;
    line(&root, 0, "// bench.arnoldc - generated by tests/gen/gen_bench.c --seed %lu --lines %lu --modules %lu", seed, lines,
         modules);
    for (m = 0; m < modules; m++) line(&root, 0, "COME WITH ME IF YOU WANT TO LIVE \"bench_m%u\"", m);
    line(&root, 0, "");
    line(&root, 0, "IT'S SHOWTIME");
    line(&root, 1, "HEY CHRISTMAS TREE xs: [8]i32 YOU SET US UP {9, 8, 7, 6, 5, 4, 3, 2}");
    line(&root, 1, "HEY CHRISTMAS TREE total: i64");
    for (m = 0; m < modules; m++) line(&root, 1, "GET TO THE CHOPPER total GET UP bench_m%u.run_all(xs)", m);
    line(&root, 1, "TALK TO THE HAND \"bench checksum \", total");
    line(&root, 1, "TALK TO THE HAND \"bench ok\"");
    line(&root, 0, "YOU HAVE BEEN TERMINATED");
    total += root.lines;
    close_out(&root);
    printf("%lu\n", total);
    return 0;
}
