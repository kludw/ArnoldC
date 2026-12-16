/* gen_bf.c - self-checking generator of random Brainfuck programs for the
 * bf2c dogfood program (REWRITE_PLAN §8 M9, decision (d3); `make gen-bf
 * N= SEED=` and, with a small N, `make dogfood-bf2c`).
 *
 * Usage:
 *   gen_bf --seed N --count K --out DIR [--start I] [--max-steps S]
 *
 * Writes DIR/p<index>.bf for index = I .. I+K-1 (6 digits) with
 *   .in    stdin bytes (always written, possibly empty)
 *   .out   expected stdout bytes
 *   .err   expected stderr (empty unless the program moves off the tape)
 *   .exit  expected exit status (0, or 1 after a run-time error)
 * computed by the reference interpreter below, which encodes bf2c's
 * definition of Brainfuck (dogfood/bf2c/README.md): 30000 u8 cells that
 * wrap, ',' leaves the cell unchanged at the end of the input, runs of + and
 * - fold into one change, consecutive > (or consecutive <) fold into one
 * move even across comment characters (but not across a + / - run that
 * cancelled out: `>+->` is two moves), and a move off the tape stops the
 * program with "NAME:LINE:COL: error: tape pointer out of range (cell C,
 * tape is 0..29999)" naming the first character of its run, after the
 * output so far. NAME is the file name without the directory (the test
 * driver runs bf2c inside DIR).
 *
 * Every program is well formed (balanced brackets, at most 8 deep) and
 * terminates within S steps (default 200000) of the reference interpreter:
 * a candidate that runs longer is thrown away and another one is drawn, so
 * program i depends only on (seed, i). The generator mixes plain runs, I/O,
 * comments and newlines with the loop idioms bf2c optimises (clear loops of
 * odd and even steps, scan loops of strides 1 to 3, multiply and copy loops
 * with step +1 and -1, loops that only look like them) and walks off both
 * ends of the tape now and then.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAPE 30000
#define MAX_SRC 16384
#define MAX_OUT 4096

typedef struct { uint64_t s; } Rng;

/* splitmix64: tiny, deterministic on every platform. */
static uint64_t rng_next(Rng *r) {
    uint64_t z = (r->s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static unsigned rng_below(Rng *r, unsigned n) { return n ? (unsigned)(rng_next(r) % n) : 0; }
static bool rng_pct(Rng *r, unsigned pct) { return rng_below(r, 100) < pct; }

typedef struct {
    char src[MAX_SRC];
    size_t len;
    bool full; /* the candidate outgrew src: it is thrown away */
    Rng rng;
} Gen;

static void put(Gen *g, char c) {
    if (g->len + 1 < MAX_SRC) g->src[g->len++] = c;
    else g->full = true;
}
static void puts_(Gen *g, const char *s) {
    while (*s) put(g, *s++);
}
static void repeat(Gen *g, char c, unsigned n) {
    while (n--) put(g, c);
}

static void comment(Gen *g) {
    static const char *words[] = {" ", "  ", "\n", " hasta ", " la vista\n", "\t", "baby", " x ", "\r\n"};
    put(g, ' ');
    puts_(g, words[rng_below(&g->rng, (unsigned)(sizeof words / sizeof *words))]);
}

static void body(Gen *g, int depth, int items);

/* a multiply / copy loop: [- >+ >>++ <<< ] with a random shape */
static void mult_loop(Gen *g) {
    int offs = 1 + (int)rng_below(&g->rng, 3), at = 0, k;
    bool up = rng_pct(&g->rng, 30);
    put(g, '[');
    if (rng_pct(&g->rng, 50)) put(g, up ? '+' : '-');
    for (k = 0; k < offs; k++) {
        int to = (int)rng_below(&g->rng, 7) - 3;
        if (to == 0) to = 1;
        if (to > at) repeat(g, '>', (unsigned)(to - at)); else repeat(g, '<', (unsigned)(at - to));
        at = to;
        repeat(g, rng_pct(&g->rng, 70) ? '+' : '-', 1 + rng_below(&g->rng, 4));
        if (rng_pct(&g->rng, 15)) comment(g);
    }
    if (at > 0) repeat(g, '<', (unsigned)at); else repeat(g, '>', (unsigned)-at);
    if (!strchr("+-", g->src[g->len - 1]) || rng_pct(&g->rng, 60)) put(g, up ? '+' : '-');
    put(g, ']');
}

static void item(Gen *g, int depth) {
    unsigned pick = rng_below(&g->rng, 100);
    if (pick < 22) {
        repeat(g, rng_pct(&g->rng, 60) ? '+' : '-', 1 + rng_below(&g->rng, rng_pct(&g->rng, 10) ? 300 : 12));
    } else if (pick < 40) {
        repeat(g, rng_pct(&g->rng, 55) ? '>' : '<', 1 + rng_below(&g->rng, 4));
    } else if (pick < 50) {
        put(g, '.');
    } else if (pick < 55) {
        put(g, ',');
    } else if (pick < 62) {
        comment(g);
    } else if (pick < 68) {
        static const char *clears[] = {"[-]", "[+]", "[---]", "[+++++]", "[--]", "[-+-]"};
        puts_(g, clears[rng_below(&g->rng, 6)]);
    } else if (pick < 73) {
        static const char *scans[] = {"[>]", "[<]", "[>>]", "[<<]", "[>>>]", "[> >]", "[<\n<]"};
        puts_(g, scans[rng_below(&g->rng, 7)]);
    } else if (pick < 81) {
        mult_loop(g);
    } else if (pick < 82) {
        /* walk off the right end now and then */
        if (rng_pct(&g->rng, 15)) puts_(g, rng_pct(&g->rng, 50) ? "+[>+]" : "+[>>>+]");
        else put(g, '.');
    } else if (depth < 8) {
        /* a counted loop: the counter cell is decremented once per round,
           so it ends unless the body changes the counter */
        put(g, '[');
        body(g, depth + 1, 1 + (int)rng_below(&g->rng, 5));
        put(g, rng_pct(&g->rng, 85) ? '-' : '+');
        put(g, ']');
    }
}

static void body(Gen *g, int depth, int items) {
    int i;
    for (i = 0; i < items; i++) item(g, depth);
}

/* ---- the reference interpreter (bf2c's definition) ---------------------- */

typedef struct {
    char kind; /* + > . , [ ] */
    int n;     /* + : change mod 256; > : signed move; [ ] : jump */
    int line, col;
} Op;

typedef struct {
    unsigned char out[MAX_OUT];
    size_t nout;
    char err[512];
    int status;
    bool too_long;
} Result;

static size_t parse(const char *src, size_t len, Op *ops) {
    size_t n = 0, i, sp = 0;
    static size_t stack[MAX_SRC];
    int line = 1, col = 0;
    int cancelled = 0; /* a + / - run cancelled out since the last op: moves do not fold across it */
    for (i = 0; i < len; i++) {
        char c = src[i];
        col++;
        if (c == '\n') { line++; col = 0; continue; }
        if (c == '+' || c == '-') {
            int d = c == '+' ? 1 : 255;
            cancelled = 0;
            if (n && ops[n - 1].kind == '+') {
                ops[n - 1].n = (ops[n - 1].n + d) % 256;
                if (ops[n - 1].n == 0) {
                    n--;
                    cancelled = 1;
                }
            } else {
                ops[n++] = (Op){'+', d, line, col};
            }
            continue;
        }
        if (c == '>' || c == '<') {
            int d = c == '>' ? 1 : -1;
            if (!cancelled && n && ops[n - 1].kind == '>' && (ops[n - 1].n > 0) == (d > 0)) ops[n - 1].n += d;
            else ops[n++] = (Op){'>', d, line, col};
        } else if (c == '.' || c == ',') {
            ops[n++] = (Op){c, 0, line, col};
        } else if (c == '[') {
            stack[sp++] = n;
            ops[n++] = (Op){'[', 0, line, col};
        } else if (c == ']') {
            size_t open = stack[--sp];
            ops[open].n = (int)n;
            ops[n++] = (Op){']', (int)open, line, col};
        }
        if (c != '\0' && strchr("<>.,[]", c)) cancelled = 0; /* a command: an op of its own */
    }
    return n;
}

static void run(const Op *ops, size_t n, const unsigned char *in, size_t nin, const char *name,
                long max_steps, Result *r) {
    static unsigned char t[TAPE];
    long p = 0, steps = 0;
    size_t pc, ip = 0;
    memset(t, 0, sizeof t);
    memset(r, 0, sizeof *r);
    for (pc = 0; pc < n; pc++) {
        const Op *o = &ops[pc];
        if (++steps > max_steps) { r->too_long = true; return; }
        switch (o->kind) {
        case '+': t[p] = (unsigned char)(t[p] + o->n); break;
        case '>': {
            long to = p + o->n;
            if (to < 0 || to >= TAPE) {
                snprintf(r->err, sizeof r->err,
                         "%s:%d:%d: error: tape pointer out of range (cell %ld, tape is 0..%d)\n", name, o->line,
                         o->col, to, TAPE - 1);
                r->status = 1;
                return;
            }
            p = to;
            break;
        }
        case '.':
            if (r->nout == MAX_OUT) { r->too_long = true; return; }
            r->out[r->nout++] = t[p];
            break;
        case ',':
            if (ip < nin) t[p] = in[ip++];
            break;
        case '[': if (!t[p]) pc = (size_t)o->n; break;
        case ']': if (t[p]) pc = (size_t)o->n; break;
        }
    }
}

static bool write_file(const char *path, const void *data, size_t n) {
    FILE *f = fopen(path, "wb");
    bool ok = f && fwrite(data, 1, n, f) == n;
    if (f && fclose(f) != 0) ok = false;
    if (!ok) fprintf(stderr, "gen_bf: cannot write %s\n", path);
    return ok;
}

int main(int argc, char **argv) {
    unsigned long long seed = 1;
    long count = 100, start = 0, max_steps = 200000, i;
    const char *out = NULL;
    static Op ops[MAX_SRC];
    int a;
    for (a = 1; a < argc; a++) {
        if (!strcmp(argv[a], "--seed") && a + 1 < argc) seed = strtoull(argv[++a], NULL, 10);
        else if (!strcmp(argv[a], "--count") && a + 1 < argc) count = strtol(argv[++a], NULL, 10);
        else if (!strcmp(argv[a], "--start") && a + 1 < argc) start = strtol(argv[++a], NULL, 10);
        else if (!strcmp(argv[a], "--max-steps") && a + 1 < argc) max_steps = strtol(argv[++a], NULL, 10);
        else if (!strcmp(argv[a], "--out") && a + 1 < argc) out = argv[++a];
        else {
            fprintf(stderr, "usage: gen_bf --seed N --count K --out DIR [--start I] [--max-steps S]\n");
            return 2;
        }
    }
    if (!out) {
        fprintf(stderr, "gen_bf: --out DIR is required\n");
        return 2;
    }
    for (i = start; i < start + count; i++) {
        Gen g;
        Result r;
        unsigned char in[32];
        size_t nin, n, k;
        char name[64], path[4096];
        unsigned attempt = 0;
        bool ok = false;
        g.rng.s = seed * 0x100000001B3ull + (uint64_t)i * 0x9E3779B97F4A7C15ull;
        snprintf(name, sizeof name, "p%06ld.bf", i);
        for (;;) {
            attempt++;
            g.len = 0;
            g.full = false;
            /* start a few cells in, so that not every program walks off the
               left end */
            repeat(&g, '>', 8 + rng_below(&g.rng, 16));
            body(&g, 0, 4 + (int)rng_below(&g.rng, 20));
            nin = rng_below(&g.rng, sizeof in);
            for (k = 0; k < nin; k++) in[k] = (unsigned char)rng_below(&g.rng, 256);
            if (g.full) {
                if (attempt > 1000) break;
                continue;
            }
            n = parse(g.src, g.len, ops);
            run(ops, n, in, nin, name, max_steps, &r);
            if (!r.too_long) {
                ok = true;
                break;
            }
            if (attempt > 1000) break;
        }
        if (!ok) {
            fprintf(stderr, "gen_bf: program %ld: no terminating candidate\n", i);
            return 1;
        }
        snprintf(path, sizeof path, "%s/p%06ld.bf", out, i);
        if (!write_file(path, g.src, g.len)) return 1;
        snprintf(path, sizeof path, "%s/p%06ld.in", out, i);
        if (!write_file(path, in, nin)) return 1;
        snprintf(path, sizeof path, "%s/p%06ld.out", out, i);
        if (!write_file(path, r.out, r.nout)) return 1;
        snprintf(path, sizeof path, "%s/p%06ld.err", out, i);
        if (!write_file(path, r.err, strlen(r.err))) return 1;
        snprintf(path, sizeof path, "%s/p%06ld.exit", out, i);
        {
            char st[8];
            snprintf(st, sizeof st, "%d\n", r.status);
            if (!write_file(path, st, strlen(st))) return 1;
        }
    }
    return 0;
}
