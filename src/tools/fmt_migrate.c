/* fmt_migrate.c - `arnoldc fmt --migrate`: the ArnoldC 1.x forms rewritten
 * in modern ArnoldC 2 (fmt_internal.h; M8 decision (d), docs/MIGRATION.md
 * "M8"). Owner: P1.
 *
 * WHAT IS REWRITTEN. The behaviour of the program in the DEFAULT dialect is
 * preserved exactly (1.x semantics included: 32-bit wrapping, the implicit
 * `return 1` of legacy methods, int truthiness, top-to-bottom chains, the
 * `%` sign rule, exit status 1 on a run-time failure):
 *
 *   chains      GET TO THE CHOPPER x / HERE IS MY INVITATION a / GET UP b /
 *               YOU'RE FIRED c / ENOUGH TALK  ->  GET TO THE CHOPPER x HERE
 *               IS MY INVITATION (a GET UP b) YOU'RE FIRED c, with exactly the
 *               parentheses that keep the top-to-bottom grouping (and those
 *               E0402 / E0405 / W0406 ask for); a step operand that is itself
 *               a binary or ternary expression is parenthesised (the chain
 *               applied the step to the whole operand, W0407). Only chains
 *               whose accumulator is i32 (every 1.x chain) are rewritten: the
 *               one-line form then computes in i32 too. A chain is KEPT when
 *               its leading constant operands would fold differently as one
 *               constant expression (an intermediate value outside i32, a
 *               division by zero, a shift count outside 0..31: the chain
 *               wraps or panics at run time where the constant expression
 *               would warn (W0311) or be rejected), when an operand spans
 *               lines, or when it has PARSE_MAX_EXPR_DEPTH - 1 steps or
 *               more (one line would be E0111; nothing is built for it).
 *               The line is written in one pass (linear in the chain). A bool step result meeting a bitwise or shift step is
 *               cast to i32 first (I'M A COP YOU IDIOT(i32, ...)), as the
 *               chain's accumulator was.
 *   calls       DO IT NOW f a b  ->  DO IT NOW f(a, b) (re-split words, W0001,
 *               become arguments as they were); GET YOUR ASS TO MARS r /
 *               DO IT NOW f a b  ->  GET TO THE CHOPPER r HERE IS MY
 *               INVITATION f(a, b). Kept when a VALUE of the callee's name is
 *               declared anywhere in the module (a legacy call looks in the
 *               function namespace first, f(...) lexically), and the
 *               read-int form (it has no modern spelling).
 *   headers     LISTEN TO ME VERY CAREFULLY f / I NEED YOUR CLOTHES ... a /
 *               GIVE THESE PEOPLE AIR  ->  LISTEN TO ME VERY CAREFULLY
 *               f(a: i32) GIVE THESE PEOPLE AIR i32 (written types are
 *               kept). Where the legacy method could fall off its end (the
 *               implicit `return 1`, W0502) and the modern rules agree that
 *               the end is reachable (E0501), `I'LL BE BACK 1` is inserted
 *               before HASTA LA VISTA, BABY; a header whose function would
 *               then warn W0507 (code after a return, which only legacy
 *               methods may have silently) is kept legacy, with the
 *               explicit `I'LL BE BACK 1` when it needs one.
 *   declarations HEY CHRISTMAS TREE x / YOU SET US UP v  ->  HEY CHRISTMAS
 *               TREE x YOU SET US UP v (IT CAN'T BE BARGAINED WITH too; the same AST).
 *   literals    a lone legacy literal outside the 16-bit range (W0005) is
 *               parenthesised: `(40000)` is an ArnoldC 2 literal with the
 *               same value in the default dialect, and no W0005; in the
 *               atom list of a legacy call that stays (where a `(` would
 *               make it a parenthesised call) it is written in
 *               hexadecimal instead: `0x9C40`, `-0x9C40`, never a 1.x
 *               literal either.
 *   comments    a comment inside a rewritten multi-line form moves, verbatim
 *               and in order, to its own line right before the statement or
 *               declaration (a trailing comment of its last line stays).
 *
 * Everything else stays as written: int-truthiness conditions (the modern
 * statements accept them), @NO PROBLEMO / @I LIED (they are 0/1 integers in
 * arithmetic), code in inactive compile-time-if arms (sema never sees it).
 * The canonical layout (fmt_print.c) then fixes the spelling (W0002).
 *
 * HOW. The whole program is loaded and checked first (sema errors: the file
 * is refused). Candidate rewrites are text edits computed from the checked
 * AST. Then, up to MAX_ROUNDS times, the edited text is loaded and checked
 * again in a fresh quiet compiler and its diagnostics decide: a diagnostic
 * inside a rewrite drops that rewrite (the form stays legacy), unless it
 * is a warning the original program already had at the same text inside
 * the rewritten range (W0205 on a parameter, W0504 on a module's first
 * method: the rewrite keeps it, it does not cause it; never W0001 W0005
 * W0407 W0502); E0501 or W0502 at a function's end inserts `I'LL BE BACK
 * 1`; W0005 parenthesises the literal (hexadecimal in an atom list); W0507
 * in a function whose header was rewritten drops the header rewrite.
 * Should the rounds meet a diagnostic no rewrite explains (or not settle),
 * every rewrite is dropped and the rounds run again from the original
 * text. The fixed point has no error and none of W0005, W0407, W0502, and
 * no W0001 outside the atom list of a call that had to stay legacy (its
 * re-split words have no other spelling there). Migrating twice is a
 * no-op: a second run finds only the forms the first one had to keep, and
 * keeps them for the same reasons. A round is linear in its diagnostics
 * and rewrites (times a logarithm): every lookup is a binary search
 * (review fix: several linear scans per diagnostic made long files
 * quadratic).
 */
#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "driver/loader.h"
#include "front/lexer.h"
#include "front/operators.h"
#include "front/parse.h"
#include "sema/scope.h"
#include "sema/sema.h"
#include "sema/types.h"
#include "tools/fmt_internal.h"
#include "util/vec.h"

#define MAX_ROUNDS 32

typedef enum RwKind {
    RW_CHAIN,
    RW_CALL,      /* DO IT NOW f a b */
    RW_MARS,      /* GET YOUR ASS TO MARS r / DO IT NOW ... */
    RW_HEADER,    /* legacy method header */
    RW_DECL,      /* two-line declaration */
    RW_RETURN,    /* inserted I'LL BE BACK 1 */
    RW_PAREN      /* (literal) or (chain step operand) */
} RwKind;

typedef struct Rw {
    RwKind kind;
    FmtEdit e;          /* in original coordinates */
    bool on;            /* applied in the next round */
    bool applied;       /* applied in the current round (olo / ohi valid) */
    const Decl *func;   /* RW_HEADER / RW_RETURN: the function */
    const Stmt *chain;  /* RW_CHAIN: the statement (for the W0407 fallback) */
    uint32_t olo, ohi;  /* [round] output range of the applied edit */
} Rw;

typedef struct BaseDiag {
    DiagCode code;
    uint32_t lo, hi;
} BaseDiag;

/* A function of the file: its range and its header / return rewrites. */
typedef struct FnEnt {
    uint32_t lo, hi;    /* open_span.lo .. close_span.hi */
    const Decl *d;
    size_t header, ret; /* indices into Mg.rw, NO_RW when none */
} FnEnt;

#define NO_RW ((size_t)-1)

/* Every ON rewrite's original range, for overlap queries in O(log n)
 * (overlaps_any's linear scan per query was quadratic on long files). */
typedef struct Ivl {
    uint32_t lo, hi;
} Ivl;

typedef struct OvIdx {
    Ivl *iv;            /* non-empty ranges sorted by lo */
    uint32_t *pmax;     /* pmax[k]: the largest hi of iv[0..k] */
    size_t n;
    uint32_t *pts;      /* empty ranges (insertions), sorted */
    size_t np;
} OvIdx;

typedef struct Mg {
    Compiler *c;
    const SourceFile *src;
    AstModule *m;
    Token *toks;        /* raw tokens of src */
    size_t ntoks;
    Rw *rw;             /* vec */
    StrId *values;      /* vec: every value name declared in the module */
    struct BaseDiag *base; /* vec: the original program's diagnostics (src
                              only), sorted by lo */
    bool *base_used;    /* [round] base[i] matched a diagnostic inside a rewrite */
    const char *why;    /* the first diagnostic no rewrite explained */
    Span *atom_lists;   /* vec: the atoms of every legacy call (a `(` there
                           would make it a parenthesised call); sorted and
                           disjoint once the candidates are collected */
    FnEnt *fns;         /* vec: the file's functions, sorted by lo */
    size_t *order;      /* vec [round]: indices of the applied rewrites, in
                           output order */
    const Stmt **repar; /* vec [round]: chains whose rewrite was dropped,
                           to get their W0407 parentheses (flush_repar) */
} Mg;

static FnEnt *fn_of(Mg *g, const Decl *d);

/* ---- text helpers ---------------------------------------------------------------------- */

static const char *span_str(Mg *g, uint32_t lo, uint32_t hi) {
    if (hi > g->src->len) hi = g->src->len;
    if (lo > hi) lo = hi;
    return arena_printf(&g->c->arena, "%.*s", (int)(hi - lo), g->src->text + lo);
}

static bool has_newline(Mg *g, uint32_t lo, uint32_t hi) {
    return hi > lo && memchr(g->src->text + lo, '\n', hi - lo) != NULL;
}

static const Expr *strip(const Expr *e) {
    while (e && e->kind == EXPR_CONV) e = e->conv.operand;
    return e;
}

static Span outer(const Expr *e) { return e->parens ? e->paren_span : e->span; }

/* Every comment in [lo, hi): `//` comments and SHUT UP comment lines, each
 * as written (trailing blanks removed), "\n"-terminated, in order. */
static const char *comments_in(Mg *g, uint32_t lo, uint32_t hi) {
    StrBuf b;
    uint32_t k = lo;
    size_t t = 0;
    strbuf_init(&b, &g->c->arena);
    {
        /* the first token at or after lo (binary search: tokens are sorted) */
        size_t a = 0, z = g->ntoks;
        while (a < z) {
            size_t mid = a + (z - a) / 2;
            if (g->toks[mid].span.lo < lo) a = mid + 1;
            else z = mid;
        }
        t = a;
    }
    while (k < hi) {
        const char *s = g->src->text;
        if (t < g->ntoks && g->toks[t].span.lo == k && g->toks[t].kind == TK_SHUT_UP) {
            uint32_t e = k;
            while (e < g->src->len && s[e] != '\n') e++;
            while (e > k && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r')) e--;
            strbuf_append(&b, s + k, e - k);
            strbuf_push(&b, '\n');
            while (k < g->src->len && s[k] != '\n') k++;
            while (t < g->ntoks && g->toks[t].span.lo < k) t++;
            continue;
        }
        if (t < g->ntoks && g->toks[t].span.lo == k) {
            k = g->toks[t].span.hi > k ? g->toks[t].span.hi : k + 1;
            t++;
            continue;
        }
        if (s[k] == '/' && k + 1 < hi && s[k + 1] == '/') {
            uint32_t e = k;
            while (e < g->src->len && s[e] != '\n') e++;
            {
                uint32_t te = e;
                while (te > k && (s[te - 1] == ' ' || s[te - 1] == '\t' || s[te - 1] == '\r')) te--;
                strbuf_append(&b, s + k, te - k);
            }
            strbuf_push(&b, '\n');
            k = e;
            continue;
        }
        k++;
    }
    return strbuf_cstr(&b);
}

static Rw *add_rw(Mg *g, RwKind kind, uint32_t lo, uint32_t hi, const char *text) {
    Rw r;
    memset(&r, 0, sizeof r);
    r.kind = kind;
    r.e.lo = lo;
    r.e.hi = hi;
    r.e.text = text;
    /* the edit texts are C strings: a range holding a NUL byte (in a
     * comment) is never rewritten, so no byte of it can be lost */
    r.on = hi <= lo || memchr(g->src->text + lo, '\0', hi - lo) == NULL;
    vec_push(&g->c->arena, g->rw, r);
    return &vec_last(g->rw);
}

static int cmp_ivl(const void *a, const void *b) {
    const Ivl *x = a, *y = b;
    return x->lo < y->lo ? -1 : x->lo > y->lo ? 1 : 0;
}

static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

static void idx_build(Mg *g, OvIdx *x) {
    size_t i, n = vec_len(g->rw);
    memset(x, 0, sizeof *x);
    x->iv = arena_alloc(&g->c->arena, (n ? n : 1) * sizeof *x->iv);
    x->pmax = arena_alloc(&g->c->arena, (n ? n : 1) * sizeof *x->pmax);
    x->pts = arena_alloc(&g->c->arena, (n ? n : 1) * sizeof *x->pts);
    for (i = 0; i < n; i++) {
        const Rw *r = &g->rw[i];
        if (!r->on) continue;
        if (r->e.lo == r->e.hi) {
            x->pts[x->np++] = r->e.lo;
        } else {
            x->iv[x->n].lo = r->e.lo;
            x->iv[x->n].hi = r->e.hi;
            x->n++;
        }
    }
    if (x->n) qsort(x->iv, x->n, sizeof *x->iv, cmp_ivl);
    if (x->np) qsort(x->pts, x->np, sizeof *x->pts, cmp_u32);
    for (i = 0; i < x->n; i++) x->pmax[i] = i && x->pmax[i - 1] > x->iv[i].hi ? x->pmax[i - 1] : x->iv[i].hi;
}

/* The number of ranges whose lo is below v. */
static size_t idx_lo_below(const OvIdx *x, uint32_t v) {
    size_t a = 0, z = x->n;
    while (a < z) {
        size_t mid = a + (z - a) / 2;
        if (x->iv[mid].lo < v) a = mid + 1;
        else z = mid;
    }
    return a;
}

/* The first point above v (np when none). */
static size_t idx_pt_above(const OvIdx *x, uint32_t v) {
    size_t a = 0, z = x->np;
    while (a < z) {
        size_t mid = a + (z - a) / 2;
        if (x->pts[mid] <= v) a = mid + 1;
        else z = mid;
    }
    return a;
}

/* Does [lo, hi) meet an ON rewrite? A replacement meets a range it
 * intersects and an insertion strictly inside it; an insertion (lo == hi)
 * meets a replacement strictly around it and an insertion at its point. */
static bool idx_overlaps(const OvIdx *x, uint32_t lo, uint32_t hi) {
    size_t k;
    if (lo < hi) {
        k = idx_lo_below(x, hi);
        if (k && x->pmax[k - 1] > lo) return true;
        k = idx_pt_above(x, lo);
        return k < x->np && x->pts[k] < hi;
    }
    k = idx_lo_below(x, lo);
    if (k && x->pmax[k - 1] > lo) return true;
    k = idx_pt_above(x, lo == 0 ? 0 : lo - 1);
    return k < x->np && x->pts[k] == lo;
}

/* ---- chains ------------------------------------------------------------------------------- */

static bool type_boolish(const Type *t) {
    t = type_unqual(t);
    return t && (t->kind == TY_BOOL || t->kind == TY_UNTYPED_BOOL);
}

/* The exact value of a constant chain operand (at most 32 bits), or false. */
static bool const_value(const Expr *conv, int64_t *v) {
    const Expr *e = strip(conv);
    if (e->kind == EXPR_INT && e->parens == 0 && e->int_lit.form != INTLIT_CHAR) {
        if (e->int_lit.magnitude > (uint64_t)2147483648u) return false;
        *v = e->int_lit.negative ? -(int64_t)e->int_lit.magnitude : (int64_t)e->int_lit.magnitude;
        return *v >= INT32_MIN && *v <= INT32_MAX;
    }
    if (e->kind == EXPR_BOOL) {
        *v = e->bool_lit.value ? 1 : 0;
        return true;
    }
    if (conv->cv.known) {
        *v = (int64_t)(int32_t)(uint32_t)conv->cv.bits;
        return true;
    }
    return false;
}

static int64_t floor_shr(int64_t a, int64_t n) {
    int64_t d = (int64_t)1 << n;
    int64_t q = a / d;
    if ((a % d) != 0 && a < 0) q--;
    return q;
}

/* One step of the constant prefix, exactly; false when the chain and the
 * constant expression could differ. */
static bool const_step(BinOp op, int64_t a, int64_t b, int64_t *r) {
    switch (op) {
    case BIN_ADD: *r = a + b; break;
    case BIN_SUB: *r = a - b; break;
    case BIN_MUL: *r = a * b; break;
    case BIN_DIV:
    case BIN_MOD:
        if (b == 0 || (a == INT32_MIN && b == -1)) return false;
        *r = op == BIN_DIV ? a / b : a % b;
        break;
    case BIN_EQ: *r = a == b; break;
    case BIN_NE: *r = a != b; break;
    case BIN_LT: *r = a < b; break;
    case BIN_LE: *r = a <= b; break;
    case BIN_GT: *r = a > b; break;
    case BIN_GE: *r = a >= b; break;
    case BIN_LAND: *r = a != 0 && b != 0; break;
    case BIN_LOR: *r = a != 0 || b != 0; break;
    case BIN_BITAND: *r = a & b; break;
    case BIN_BITOR: *r = a | b; break;
    case BIN_BITXOR: *r = a ^ b; break;
    case BIN_SHL:
        if (b < 0 || b > 31) return false;
        *r = a * ((int64_t)1 << b);
        break;
    case BIN_SHR:
        if (b < 0 || b > 31) return false;
        *r = floor_shr(a, b);
        break;
    default: return false;
    }
    return *r >= INT32_MIN && *r <= INT32_MAX;
}

static bool is_compound(const Expr *e) {
    return e->parens == 0 && (e->kind == EXPR_BINARY || e->kind == EXPR_TERNARY);
}

static OpPrec prec_of(const Expr *e) {
    if (e->parens) return PREC_POSTFIX;
    if (e->kind == EXPR_BINARY) return binop_prec(e->binary.op);
    if (e->kind == EXPR_TERNARY) return PREC_TERNARY;
    return PREC_POSTFIX;
}

static bool cmp_class(OpClass k) { return k == OPC_REL || k == OPC_EQ; }

/* The left operand needs parentheses under `op`: a looser operator, a
 * comparison under a comparison (E0402), a comparison and a bitwise
 * operator (E0405), && and || mixed (W0406). */
static bool left_needs_parens(OpPrec lp, BinOp lop, BinOp op) {
    OpPrec p = binop_prec(op);
    OpClass lk = lop == BIN_NONE ? OPC_NONE : binop_class(lop), k = binop_class(op);
    if (lp == PREC_POSTFIX) return false;
    if (lp < p) return true;
    if (lp == p && cmp_class(k)) return true;
    if (cmp_class(lk) && cmp_class(k)) return true; /* E0402 */
    if ((cmp_class(lk) && k == OPC_BITWISE) || (lk == OPC_BITWISE && cmp_class(k))) return true;
    if (lk == OPC_LOGICAL && k == OPC_LOGICAL && lop != op) return true;
    if (lp == PREC_TERNARY) return true;
    return false;
}

#define CAST_I32_OPEN "I'M A COP YOU IDIOT(i32, "

/* A kept chain's mixed step operands get parentheses (W0407). `x`, when
 * not NULL, holds the rewrites they must not meet; while the candidates
 * are collected nothing else can meet a chain's step operand. */
static void parenthesise_steps_in(Mg *g, const Stmt *s, const OvIdx *x) {
    const Expr *ch = s->assign.value;
    size_t i;
    for (i = 0; i < vec_len(ch->chain.steps); i++) {
        const Expr *o = strip(ch->chain.steps[i].operand);
        Span sp;
        if (!o || !is_compound(o)) continue;
        sp = outer(o);
        if (has_newline(g, sp.lo, sp.hi) || (x && idx_overlaps(x, sp.lo, sp.hi))) continue;
        add_rw(g, RW_PAREN, sp.lo, sp.hi, arena_printf(&g->c->arena, "(%s)", span_str(g, sp.lo, sp.hi)));
    }
}

/* The parentheses of every chain dropped this round, checked against the
 * rewrites that are on now (one index for all of them). */
static void flush_repar(Mg *g) {
    OvIdx x;
    size_t i;
    if (vec_len(g->repar) == 0) return;
    idx_build(g, &x);
    for (i = 0; i < vec_len(g->repar); i++) parenthesise_steps_in(g, g->repar[i], &x);
    vec_truncate(g->repar, 0);
}

/* How a chain step wraps the accumulated text (its left operand) or its
 * own operand (right) in the one-line form. */
enum { WRAP_NONE, WRAP_PAREN, WRAP_CAST };

/* The one-line form is written in one pass into one buffer: every step's
 * wrapping decisions are made first (they depend only on the previous
 * step), then the opening parentheses and casts of the left operands go
 * out as a prefix (the last step's outermost) followed by each step.
 * (Review fix: building the accumulated text step by step was quadratic
 * in time and memory on long chains, and a chain too long for the parser's
 * expression bound is now kept without building anything.) */
static void chain_rw(Mg *g, const Stmt *s) {
    const Expr *ch = s->assign.value, *target = s->assign.target, *init;
    const Type *T = ch && ch->type ? type_unqual(ch->type) : NULL;
    OpPrec ap;
    BinOp aop = BIN_NONE;
    bool abool, constant;
    int64_t cv = 0;
    size_t i, n;
    unsigned char *lw, *rw;
    Span ts;
    StrBuf b;
    Rw *r;
    if (!ch || ch->kind != EXPR_CHAIN || !ch->chain.init || !target) return;
    if (!T || T->kind != TY_I32) {
        parenthesise_steps_in(g, s, NULL);
        return;
    }
    n = vec_len(ch->chain.steps);
    /* one binary node per step: a chain this long is E0111 as one line */
    if (n + 1 >= PARSE_MAX_EXPR_DEPTH) goto keep;
    init = strip(ch->chain.init);
    ts = outer(target);
    if (has_newline(g, ts.lo, ts.hi) || has_newline(g, outer(init).lo, outer(init).hi)) goto keep;
    ap = prec_of(init);
    if (init->kind == EXPR_BINARY && !init->parens) aop = init->binary.op;
    abool = type_boolish(init->type);
    constant = const_value(ch->chain.init, &cv);
    lw = arena_alloc(&g->c->arena, n + 1);
    rw = arena_alloc(&g->c->arena, n + 1);
    for (i = 0; i < n; i++) {
        const ChainStep *st = &ch->chain.steps[i];
        const Expr *o = strip(st->operand);
        OpClass k = binop_class(st->op);
        Span os = outer(o);
        int64_t ov;
        if (has_newline(g, os.lo, os.hi)) goto keep;
        if (constant) {
            if (const_value(st->operand, &ov)) {
                if (!const_step(st->op, cv, ov, &cv)) goto keep;
            } else {
                constant = false;
            }
        }
        if (abool && (k == OPC_BITWISE || k == OPC_SHIFT)) lw[i] = WRAP_CAST;
        else if (left_needs_parens(ap, aop, st->op)) lw[i] = WRAP_PAREN;
        else lw[i] = WRAP_NONE;
        if (type_boolish(o->type) && (k == OPC_BITWISE || k == OPC_SHIFT)) rw[i] = WRAP_CAST;
        else if (is_compound(o)) rw[i] = WRAP_PAREN;
        else rw[i] = WRAP_NONE;
        ap = binop_prec(st->op);
        aop = st->op;
        abool = cmp_class(k) || k == OPC_LOGICAL;
    }
    strbuf_init(&b, &g->c->arena);
    strbuf_puts(&b, comments_in(g, s->span.lo, s->assign.end_span.hi));
    strbuf_puts(&b, "GET TO THE CHOPPER ");
    strbuf_append(&b, g->src->text + ts.lo, ts.hi - ts.lo);
    strbuf_puts(&b, " HERE IS MY INVITATION ");
    for (i = n; i-- > 0;) {
        if (lw[i] == WRAP_CAST) strbuf_puts(&b, CAST_I32_OPEN);
        else if (lw[i] == WRAP_PAREN) strbuf_push(&b, '(');
    }
    strbuf_append(&b, g->src->text + outer(init).lo, outer(init).hi - outer(init).lo);
    for (i = 0; i < n; i++) {
        const ChainStep *st = &ch->chain.steps[i];
        Span os = outer(strip(st->operand));
        if (lw[i] != WRAP_NONE) strbuf_push(&b, ')');
        strbuf_push(&b, ' ');
        strbuf_append(&b, g->src->text + st->op_span.lo, st->op_span.hi - st->op_span.lo);
        strbuf_push(&b, ' ');
        if (rw[i] == WRAP_CAST) strbuf_puts(&b, CAST_I32_OPEN);
        else if (rw[i] == WRAP_PAREN) strbuf_push(&b, '(');
        strbuf_append(&b, g->src->text + os.lo, os.hi - os.lo);
        if (rw[i] != WRAP_NONE) strbuf_push(&b, ')');
    }
    r = add_rw(g, RW_CHAIN, s->span.lo, s->assign.end_span.hi, strbuf_cstr(&b));
    r->chain = s;
    return;
keep:
    parenthesise_steps_in(g, s, NULL);
}

/* ---- calls ------------------------------------------------------------------------------- */

/* g->values is sorted by address (StrIds are interned): binary search. */
static bool name_is_value(Mg *g, StrId name) {
    size_t a = 0, z = vec_len(g->values);
    while (a < z) {
        size_t mid = a + (z - a) / 2;
        if ((uintptr_t)g->values[mid] == (uintptr_t)name) return true;
        if ((uintptr_t)g->values[mid] < (uintptr_t)name) a = mid + 1;
        else z = mid;
    }
    return false;
}

/* `f(a, b)` for a legacy call, or NULL. */
static const char *paren_call_text(Mg *g, const Expr *call) {
    const Expr *callee = call->call.callee;
    StrBuf b;
    size_t i;
    if (!callee || callee->kind != EXPR_NAME || !callee->name.name || name_is_value(g, callee->name.name)) return NULL;
    strbuf_init(&b, &g->c->arena);
    strbuf_puts(&b, span_str(g, callee->span.lo, callee->span.hi));
    strbuf_push(&b, '(');
    for (i = 0; i < vec_len(call->call.args); i++) {
        const Expr *a = strip(call->call.args[i]);
        Span sp = outer(a);
        if (i) strbuf_puts(&b, ", ");
        strbuf_puts(&b, span_str(g, sp.lo, sp.hi));
    }
    strbuf_push(&b, ')');
    return strbuf_cstr(&b);
}

/* The source range of a legacy call: callee through the last atom. */
static uint32_t call_end(const Expr *call) {
    size_t n = vec_len(call->call.args);
    if (n == 0) return call->call.callee->span.hi;
    return outer(strip(call->call.args[n - 1])).hi;
}

static void call_rw(Mg *g, const Stmt *s) {
    const Expr *call = s->call.call;
    const char *text = NULL;
    uint32_t lo, hi;
    if (!call) return;
    if (call->kind == EXPR_CALL && call->call.form == CALL_LEGACY && call->call.callee)
        vec_push(&g->c->arena, g->atom_lists, span_make(g->src->id, call->call.callee->span.hi, call_end(call)));
    if (call->kind == EXPR_CALL && call->call.form == CALL_LEGACY) {
        text = paren_call_text(g, call);
        if (!text) return;
        lo = call->call.callee->span.lo;
        hi = call_end(call);
    } else if (call->kind == EXPR_CALL) {
        lo = call->span.lo;
        hi = call->call.args_span.hi;
        if (call->parens || has_newline(g, lo, hi)) return;
        text = NULL;
    } else {
        return; /* read-int: no modern spelling */
    }
    if (!s->call.target) {
        if (call->call.form == CALL_LEGACY) add_rw(g, RW_CALL, lo, hi, text);
        return;
    }
    {
        Span ts = outer(s->call.target);
        const char *ctext = text ? text : span_str(g, lo, hi);
        if (span_is_none(s->call.mars_span) || has_newline(g, ts.lo, ts.hi)) return;
        add_rw(g, RW_MARS, s->call.mars_span.lo, hi,
               arena_printf(&g->c->arena, "%sGET TO THE CHOPPER %s HERE IS MY INVITATION %s",
                            comments_in(g, ts.hi, lo), span_str(g, ts.lo, ts.hi), ctext));
    }
}

/* ---- declarations ------------------------------------------------------------------------ */

static void decl_rw(Mg *g, const VarDecl *v, uint32_t stmt_lo) {
    uint32_t head_end;
    if (!v->init || !v->init_next_line || span_is_none(v->init_span)) return;
    head_end = v->type ? v->type->span.hi : v->name.span.hi;
    if (head_end <= stmt_lo || head_end > v->init_span.lo) return;
    add_rw(g, RW_DECL, stmt_lo, v->init_span.lo,
           arena_printf(&g->c->arena, "%s%s ", comments_in(g, head_end, v->init_span.lo),
                        span_str(g, stmt_lo, head_end)));
}

/* ---- headers ----------------------------------------------------------------------------- */

static void header_rw(Mg *g, const Decl *d) {
    const FuncDecl *f = &d->func;
    StrBuf b;
    size_t i;
    uint32_t end;
    Rw *r;
    if (d->kind != DECL_FUNC || f->header != FUNC_HEADER_LEGACY || !f->name.name) return;
    end = f->name.span.hi;
    for (i = 0; i < vec_len(f->params); i++) {
        const Param *p = &f->params[i];
        uint32_t e = p->type ? p->type->span.hi : p->name.span.hi;
        if (e > end) end = e;
    }
    if (f->returns_value) {
        uint32_t e = f->ret_type ? f->ret_type->span.hi : f->returns_span.hi;
        if (e > end) end = e;
    }
    strbuf_init(&b, &g->c->arena);
    strbuf_puts(&b, comments_in(g, f->name.span.hi, end));
    strbuf_puts(&b, span_str(g, f->open_span.lo, f->name.span.hi));
    strbuf_push(&b, '(');
    for (i = 0; i < vec_len(f->params); i++) {
        const Param *p = &f->params[i];
        if (i) strbuf_puts(&b, ", ");
        strbuf_puts(&b, span_str(g, p->name.span.lo, p->name.span.hi));
        strbuf_puts(&b, ": ");
        strbuf_puts(&b, p->type ? span_str(g, p->type->span.lo, p->type->span.hi) : "i32");
    }
    strbuf_push(&b, ')');
    if (f->returns_value) {
        strbuf_puts(&b, " GIVE THESE PEOPLE AIR ");
        strbuf_puts(&b, f->ret_type ? span_str(g, f->ret_type->span.lo, f->ret_type->span.hi) : "i32");
    }
    r = add_rw(g, RW_HEADER, f->open_span.lo, end, strbuf_cstr(&b));
    r->func = d;
    {
        FnEnt *fe = fn_of(g, d);
        if (fe) fe->header = vec_len(g->rw) - 1;
    }
}

/* ---- the walk ---------------------------------------------------------------------------- */

static void walk_block(Mg *g, const Block *b);

static void walk_stmt(Mg *g, const Stmt *s) {
    size_t i;
    for (;;) { /* else-if chains iteratively */
        switch (s->kind) {
        case STMT_DECL: decl_rw(g, &s->decl, s->span.lo); return;
        case STMT_ASSIGN:
            if (s->assign.form == ASSIGN_CHAIN) chain_rw(g, s);
            return;
        case STMT_CALL: call_rw(g, s); return;
        case STMT_IF:
            walk_block(g, &s->if_.then_block);
            if (!s->if_.has_else) return;
            if (vec_len(s->if_.else_block.stmts) == 1 && s->if_.else_block.stmts[0]->kind == STMT_IF &&
                s->if_.else_block.stmts[0]->if_.is_else_if) {
                s = s->if_.else_block.stmts[0];
                continue;
            }
            walk_block(g, &s->if_.else_block);
            return;
        case STMT_WHILE: walk_block(g, &s->while_.body); return;
        case STMT_FOR: walk_block(g, &s->for_.body); return;
        case STMT_FOR_IN: walk_block(g, &s->for_in.body); return;
        case STMT_DO_WHILE: walk_block(g, &s->do_.body); return;
        case STMT_SWITCH:
            for (i = 0; i < vec_len(s->switch_.cases); i++) walk_block(g, &s->switch_.cases[i].body);
            return;
        case STMT_DEFER:
            if (s->defer.body && s->defer.body->kind == STMT_CALL) call_rw(g, s->defer.body);
            return;
        default: return;
        }
    }
}

static void walk_block(Mg *g, const Block *b) {
    size_t i;
    for (i = 0; i < vec_len(b->stmts); i++) walk_stmt(g, b->stmts[i]);
}

/* The names of every function VALUE (a local, parameter or global of fn
 * type) of the module: `DO IT NOW f a` calls the method f even when such a
 * value is in scope, `DO IT NOW f(a)` would call the value. A value of
 * another type in scope makes f(...) an error (E0208), which the rounds
 * see; this one would silently change the callee. */
static void push_if_fn(Mg *g, const Symbol *sym) {
    if (sym && sym->name && sym->type && type_is_fn(type_unqual(sym->type)))
        vec_push(&g->c->arena, g->values, sym->name);
}

static int cmp_strid(const void *a, const void *b) {
    uintptr_t x = (uintptr_t) * (const StrId *)a, y = (uintptr_t) * (const StrId *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

static void collect_values(Mg *g) {
    AstModule *m = g->m;
    size_t i, j;
    for (i = 0; i < vec_len(m->globals); i++) push_if_fn(g, m->globals[i]->var.sym);
    for (i = 0; i < vec_len(m->externs); i++)
        if (m->externs[i]->kind == DECL_EXTERN_VAR) push_if_fn(g, m->externs[i]->var.sym);
    for (i = 0; i < vec_len(m->decls); i++) {
        const FuncDecl *f = &m->decls[i]->func;
        for (j = 0; j < vec_len(f->locals); j++) push_if_fn(g, f->locals[j]);
    }
    if (vec_len(g->values)) qsort(g->values, vec_len(g->values), sizeof *g->values, cmp_strid);
}

static bool in_src(const Mg *g, uint32_t lo) { return lo <= g->src->len; }

static void collect_candidates(Mg *g) {
    AstModule *m = g->m;
    size_t i;
    for (i = 0; i < vec_len(m->globals); i++) {
        const Decl *d = m->globals[i];
        if (d->span.file == g->src->id && in_src(g, d->span.lo)) decl_rw(g, &d->var, d->span.lo);
    }
    for (i = 0; i < vec_len(m->decls); i++) {
        const Decl *d = m->decls[i];
        if (d->span.file != g->src->id) continue;
        header_rw(g, d);
        walk_block(g, &d->func.body);
    }
}

/* ---- rounds ------------------------------------------------------------------------------ */

static int cmp_rw(const void *a, const void *b) {
    const Rw *x = *(Rw *const *)a, *y = *(Rw *const *)b;
    if (x->e.lo != y->e.lo) return x->e.lo < y->e.lo ? -1 : 1;
    return (x->e.hi > x->e.lo) - (y->e.hi > y->e.lo); /* an insertion before a replacement */
}

/* The text with every enabled rewrite applied; records each one's output
 * range and the output order (Mg.order, indices: g->rw may grow while
 * the round reads it). */
static const char *apply(Mg *g, size_t *len) {
    Rw **on = NULL;
    FmtEdit *edits = NULL;
    size_t i, n;
    const char *text;
    int64_t shift = 0;
    for (i = 0; i < vec_len(g->rw); i++) {
        g->rw[i].applied = g->rw[i].on;
        if (g->rw[i].on) vec_push(&g->c->arena, on, &g->rw[i]);
    }
    n = vec_len(on);
    if (n) qsort(on, n, sizeof *on, cmp_rw);
    vec_truncate(g->order, 0);
    for (i = 0; i < n; i++) {
        size_t tl = strlen(on[i]->e.text);
        vec_push(&g->c->arena, edits, on[i]->e);
        vec_push(&g->c->arena, g->order, (size_t)(on[i] - g->rw));
        on[i]->olo = (uint32_t)((int64_t)on[i]->e.lo + shift);
        on[i]->ohi = (uint32_t)((int64_t)on[i]->olo + (int64_t)tl);
        shift += (int64_t)tl - (int64_t)(on[i]->e.hi - on[i]->e.lo);
    }
    text = fmt_apply_edits(g->c, g->src, edits, len);
    return text;
}

/* fmt_apply_edits re-inserts CRs (it writes file bytes): map an offset of
 * the round's NORMALISED text to the rewrite containing it (its index)
 * and to the original offset (*orig) otherwise (NO_RW). Normalised offsets
 * are what the applied ranges above count, since CRs are dropped again on
 * load. The applied rewrites do not overlap in the output and every one
 * writes some text, so a binary search on olo finds the candidate. */
static size_t rw_at(Mg *g, uint32_t o, uint32_t *orig) {
    size_t a = 0, z = vec_len(g->order);
    while (a < z) { /* the first rewrite with olo > o */
        size_t mid = a + (z - a) / 2;
        if (g->rw[g->order[mid]].olo <= o) a = mid + 1;
        else z = mid;
    }
    if (a > 0) {
        const Rw *r = &g->rw[g->order[a - 1]];
        if (o < r->ohi) return g->order[a - 1];
        *orig = (uint32_t)((int64_t)o - ((int64_t)r->ohi - (int64_t)r->e.hi));
        return NO_RW;
    }
    *orig = o;
    return NO_RW;
}

static int cmp_fn(const void *a, const void *b) {
    const FnEnt *x = a, *y = b;
    return x->lo < y->lo ? -1 : x->lo > y->lo ? 1 : 0;
}

static void collect_fns(Mg *g) {
    size_t i;
    for (i = 0; i < vec_len(g->m->decls); i++) {
        const Decl *d = g->m->decls[i];
        FnEnt f;
        if (d->span.file != g->src->id || span_is_none(d->func.close_span)) continue;
        f.lo = d->func.open_span.lo;
        f.hi = d->func.close_span.hi;
        f.d = d;
        f.header = f.ret = NO_RW;
        vec_push(&g->c->arena, g->fns, f);
    }
    if (vec_len(g->fns)) qsort(g->fns, vec_len(g->fns), sizeof *g->fns, cmp_fn);
}

/* The function containing original offset o (functions do not nest). */
static FnEnt *func_at(Mg *g, uint32_t o) {
    size_t a = 0, z = vec_len(g->fns);
    while (a < z) {
        size_t mid = a + (z - a) / 2;
        if (g->fns[mid].lo <= o) a = mid + 1;
        else z = mid;
    }
    if (a > 0 && o <= g->fns[a - 1].hi) return &g->fns[a - 1];
    return NULL;
}

static FnEnt *fn_of(Mg *g, const Decl *d) {
    FnEnt *f = func_at(g, d->func.open_span.lo);
    return f && f->d == d ? f : NULL;
}

static int cmp_base(const void *a, const void *b) {
    const BaseDiag *x = a, *y = b;
    if (x->lo != y->lo) return x->lo < y->lo ? -1 : 1;
    return (int)x->code - (int)y->code;
}

/* The first base diagnostic with lo >= v. */
static size_t base_from(const Mg *g, uint32_t v) {
    size_t a = 0, z = vec_len(g->base);
    while (a < z) {
        size_t mid = a + (z - a) / 2;
        if (g->base[mid].lo < v) a = mid + 1;
        else z = mid;
    }
    return a;
}

static bool in_base(const Mg *g, DiagCode code, uint32_t lo) {
    size_t i;
    for (i = base_from(g, lo); i < vec_len(g->base) && g->base[i].lo == lo; i++)
        if (g->base[i].code == code) return true;
    return false;
}

/* A warning inside an applied rewrite that the original program already
 * had at the same text inside the rewritten range (W0205 on a parameter of
 * a legacy header, W0504 on the first method of a module, ...): the
 * rewrite keeps it, it does not cause it. Each original warning matches
 * once per round. The warnings --migrate exists to remove never match. */
static bool kept_warning(Mg *g, const Rw *r, const Diagnostic *d, const char *text, size_t len) {
    size_t i;
    uint32_t dl = d->span.hi >= d->span.lo ? d->span.hi - d->span.lo : 0;
    if (d->severity == SEV_ERROR || d->code == DIAG_W0001 || d->code == DIAG_W0005 || d->code == DIAG_W0407 ||
        d->code == DIAG_W0502)
        return false;
    if (d->span.hi > len) return false;
    for (i = base_from(g, r->e.lo); i < vec_len(g->base) && g->base[i].lo < r->e.hi; i++) {
        const BaseDiag *b = &g->base[i];
        if (g->base_used[i] || b->code != d->code || b->hi - b->lo != dl || b->hi > r->e.hi) continue;
        if (memcmp(g->src->text + b->lo, text + d->span.lo, dl) != 0) continue;
        g->base_used[i] = true;
        return true;
    }
    return false;
}

static void quiet_options(const Compiler *c, Options *o) {
    *o = c->opts;
    o->std = STD_T2;
    o->plain = true;
    o->color = COLOR_NEVER;
    o->error_limit = 0;
    o->wflags = NULL;
    o->nwflags = 0;
    o->command = CMD_CHECK;
}

static void note_why(Mg *g, Compiler *q, const Diagnostic *d) {
    LineCol lc;
    const SourceFile *f;
    if (g->why) return;
    f = source_get(&q->sources, d->span.file);
    lc = f ? source_line_col(f, d->span.lo) : source_line_col(g->src, 0);
    g->why = arena_printf(&g->c->arena, "%s at %u:%u of the rewritten text%s%s: %s", diag_info(d->code)->id,
                          (unsigned)lc.line, (unsigned)lc.col, f && f->id != 1 ? " in " : "", f && f->id != 1 ? f->path : "",
                          d->msg);
}

/* A literal to rewrite after the diagnostics of a round are read. */
typedef struct Pend {
    uint32_t lo, hi;
    bool hex;
} Pend;

static int cmp_pend(const void *a, const void *b) {
    const Pend *x = a, *y = b;
    return x->lo < y->lo ? -1 : x->lo > y->lo ? 1 : 0;
}

/* Is [lo, hi) inside the atoms of a legacy call? */
static bool in_atom_list(const Mg *g, uint32_t lo, uint32_t hi) {
    size_t a = 0, z = vec_len(g->atom_lists);
    while (a < z) {
        size_t mid = a + (z - a) / 2;
        if (g->atom_lists[mid].lo <= lo) a = mid + 1;
        else z = mid;
    }
    return a > 0 && hi <= g->atom_lists[a - 1].hi;
}

static int cmp_span_lo(const void *a, const void *b) {
    const Span *x = a, *y = b;
    return x->lo < y->lo ? -1 : x->lo > y->lo ? 1 : 0;
}

/* The same value as a hexadecimal literal: `96181` -> `0x177B5`, `-96181`
 * -> `-0x177B5`. A legacy atom list cannot take `(96181)` (a `(` there
 * makes it a parenthesised call), and a hexadecimal literal is never a
 * 1.x literal: the same value in the default dialect, and no W0005. */
static const char *hex_literal(Mg *g, uint32_t lo, uint32_t hi) {
    const char *t = g->src->text;
    bool neg = lo < hi && t[lo] == '-';
    uint64_t v = 0;
    uint32_t k;
    for (k = lo + (neg ? 1u : 0u); k < hi; k++) {
        if (t[k] < '0' || t[k] > '9' || v > UINT64_MAX / 16) return NULL;
        v = v * 10 + (uint64_t)(t[k] - '0');
    }
    if (k == lo + (neg ? 1u : 0u)) return NULL;
    return arena_printf(&g->c->arena, "%s0x%llX", neg ? "-" : "", (unsigned long long)v);
}

/* One round: check the edited text; adjust the rewrites. Returns true when
 * nothing changed (a fixed point); *ok false when an error could not be
 * attributed to a rewrite. Linear in the diagnostics (times a logarithm):
 * every lookup is a binary search, and the rewrites a round adds are added
 * after its diagnostics are read. */
static bool round_once(Mg *g, bool *ok) {
    Compiler q;
    Options o;
    const SourceFile *root;
    AstProgram *prog;
    size_t len, i;
    const char *text = apply(g, &len);
    bool changed = false;
    OvIdx x;
    Pend *pend = NULL;
    quiet_options(g->c, &o);
    compiler_init(&q, &o);
    root = source_add(&q.sources, g->src->path, text, len);
    /* parsed as a module, like the original (no E0108 for a file with no
     * declaration) */
    prog = loader_load_program_src(&q, root, parse_imported_module(&q, root));
    if (!diag_has_errors(&q.diag)) (void)sema_check_program(&q, prog);
    idx_build(g, &x); /* the rewrites of this round */
    for (i = 0; i < vec_len(g->base); i++) g->base_used[i] = false;
    *ok = true;
    for (i = 0; i < vec_len(q.diag.diags); i++) {
        const Diagnostic *d = q.diag.diags[i];
        uint32_t orig = 0;
        size_t ri;
        if (d->span.file != root->id) {
            if (d->severity == SEV_ERROR) {
                *ok = false;
                note_why(g, &q, d);
            }
            continue;
        }
        ri = rw_at(g, d->span.lo, &orig);
        if (ri != NO_RW) {
            Rw *r = &g->rw[ri];
            if (r->kind == RW_RETURN || r->kind == RW_PAREN) {
                if (d->severity == SEV_ERROR) {
                    *ok = false;
                    note_why(g, &q, d);
                }
                continue;
            }
            if (d->code == DIAG_W0002) continue; /* the printer adds the comma */
            if (kept_warning(g, r, d, root->text, root->len)) continue;
            if (r->on) {
                r->on = false;
                changed = true;
                if (r->kind == RW_CHAIN && r->chain) vec_push(&g->c->arena, g->repar, r->chain);
            }
            continue;
        }
        if (d->code == DIAG_E0501 || d->code == DIAG_W0502) {
            FnEnt *f = func_at(g, orig);
            if (f && f->ret == NO_RW) {
                Rw *nr = add_rw(g, RW_RETURN, f->d->func.close_span.lo, f->d->func.close_span.lo, "I'LL BE BACK 1\n");
                nr->func = f->d;
                f->ret = vec_len(g->rw) - 1;
                changed = true;
            } else if (f && !g->rw[f->ret].on) {
                g->rw[f->ret].on = true; /* dropped with every rewrite: needed again */
                changed = true;
            } else if (d->severity == SEV_ERROR) {
                *ok = false;
                note_why(g, &q, d);
            }
            continue;
        }
        if (d->code == DIAG_W0005) {
            Pend pd;
            pd.lo = orig;
            pd.hi = orig + (d->span.hi - d->span.lo);
            pd.hex = in_atom_list(g, pd.lo, pd.hi);
            if (!idx_overlaps(&x, pd.lo, pd.hi)) vec_push(&g->c->arena, pend, pd);
            continue;
        }
        if (d->severity != SEV_ERROR && in_base(g, d->code, orig)) continue;
        {
            /* a new diagnostic outside every rewrite: the function's header
             * rewrite changed its rules (W0507), or worse */
            FnEnt *f = func_at(g, orig);
            if (f && f->header != NO_RW && g->rw[f->header].on) {
                g->rw[f->header].on = false;
                changed = true;
            } else if (d->severity == SEV_ERROR) {
                *ok = false;
                note_why(g, &q, d);
            }
        }
    }
    compiler_free(&q);
    /* W0005: `(40000)`, or `0x9C40` in a legacy atom list */
    if (vec_len(pend)) qsort(pend, vec_len(pend), sizeof *pend, cmp_pend);
    for (i = 0; i < vec_len(pend); i++) {
        const char *t;
        if (i > 0 && pend[i].lo < pend[i - 1].hi) continue; /* reported twice */
        t = pend[i].hex ? hex_literal(g, pend[i].lo, pend[i].hi)
                        : arena_printf(&g->c->arena, "(%s)", span_str(g, pend[i].lo, pend[i].hi));
        if (!t) continue;
        add_rw(g, RW_PAREN, pend[i].lo, pend[i].hi, t);
        changed = true;
    }
    flush_repar(g);
    return !changed;
}

bool fmt_migrate(Compiler *c, const SourceFile *src, AstModule *m, StrBuf *out) {
    Mg g;
    AstProgram *prog;
    size_t i, len;
    const char *text;
    bool ok = true;
    if (c->opts.std == STD_T1) {
        Diagnostic *d = diag_report(&c->diag, DIAG_E0637, span_none(),
                                    "`arnoldc fmt --migrate` writes ArnoldC 2: it cannot be combined with --std=t1");
        diag_help(&c->diag, d, "drop --std=t1 (the migrated program keeps the default dialect's behaviour)");
        return false;
    }
    memset(&g, 0, sizeof g);
    g.c = c;
    g.src = src;
    g.m = m;
    prog = loader_load_program_src(c, src, m);
    if (diag_has_errors(&c->diag)) return false;
    if (!sema_check_program(c, prog) || diag_has_errors(&c->diag)) return false;
    for (i = 0; i < vec_len(c->diag.diags); i++) {
        const Diagnostic *d = c->diag.diags[i];
        if (d->span.file == src->id) {
            BaseDiag bd;
            bd.code = d->code;
            bd.lo = d->span.lo;
            bd.hi = d->span.hi >= d->span.lo ? d->span.hi : d->span.lo;
            vec_push(&c->arena, g.base, bd);
        }
    }
    if (vec_len(g.base)) qsort(g.base, vec_len(g.base), sizeof *g.base, cmp_base);
    g.base_used = arena_alloc(&c->arena, vec_len(g.base) + 1);
    g.toks = lex_tokens_quiet(c, src, &g.ntoks);
    collect_values(&g);
    collect_fns(&g);
    collect_candidates(&g);
    if (vec_len(g.atom_lists)) qsort(g.atom_lists, vec_len(g.atom_lists), sizeof *g.atom_lists, cmp_span_lo);
    {
        /* rounds until a fixed point that checks clean; if that fails
         * (a diagnostic no rewrite explains, or no fixed point), give up
         * every rewrite and settle again: the text is then the original
         * (which checked clean) plus only the `I'LL BE BACK 1` and literal
         * rewrites the rounds add back - a smaller migration, never a
         * wrong one */
        int attempt;
        bool settled = false;
        for (attempt = 0; attempt < 2 && !settled; attempt++) {
            if (attempt == 1) {
                size_t n = vec_len(g.rw);
                for (i = 0; i < n; i++) g.rw[i].on = false;
                for (i = 0; i < n; i++) /* the kept chains still get W0407's parentheses */
                    if (g.rw[i].kind == RW_CHAIN && g.rw[i].chain) vec_push(&c->arena, g.repar, g.rw[i].chain);
                flush_repar(&g);
            }
            for (i = 0; i < MAX_ROUNDS; i++) {
                bool fixed = round_once(&g, &ok);
                if (!ok) break;
                if (fixed) {
                    settled = true;
                    break;
                }
            }
        }
        if (!settled) ok = false;
    }
    if (!ok) {
        Diagnostic *d = diag_report(&c->diag, DIAG_E0699, span_none(),
                                    "I'M A CYBORG, NOT PERFECT: internal compiler error: `arnoldc fmt --migrate` "
                                    "could not migrate `%s` without changing it",
                                    src->path);
        if (g.why) diag_note(&c->diag, d, span_none(), "%s", g.why);
        diag_note(&c->diag, d, span_none(), "the file was left unchanged");
        return false;
    }
    text = apply(&g, &len); /* file bytes: the CRs of CRLFs are back */
    strbuf_append(out, text, len);
    return true;
}
