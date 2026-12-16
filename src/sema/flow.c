/* flow.c - pass 3 (§4.6): the implicit `return 1` of legacy methods, and
 * (M3) E0501 for typed functions and W0507 for unreachable code.
 *
 * 1.x ended every value-returning method with ICONST_1 / IRETURN
 * (MethodNode.generate), so falling off the end returned 1. That is kept:
 * when the end of a GIVE THESE PEOPLE AIR method is reachable,
 * FuncDecl.implicit_return is set and W0502 is reported at HASTA LA VISTA,
 * BABY. Reachability is structural: a block's end is unreachable once one
 * of its statements is I'LL BE BACK or an if/else whose two branches both
 * end unreachable. A while loop never makes the end unreachable (not even
 * STICK AROUND @NO PROBLEMO), and main never gets the warning. M3: only
 * sig->legacy functions follow this rule (`I WON'T BE BACK` also ends a
 * block here: 1.x programs never contain it, so no legacy diagnostic
 * changes).
 *
 * M3, every other value-returning function except main: E0501 when its body
 * "can complete normally" (sema.h M3 FLOW, Java's rule reduced to M3):
 *   I'LL BE BACK, I WON'T BE BACK, GET OUT, DON'T DISTURB ...   never;
 *   a block: iff every statement in it can (a statement that cannot makes
 *     the rest of the block unreachable: W0507 below);
 *   if without else: always; if / else-if / else: iff some branch can;
 *   switch: iff it has no default or some arm's body can;
 *   STICK AROUND: iff its condition is not the constant true or some
 *     GET OUT targets it;
 *   COME ON DO IT: iff ((its body can or some DON'T DISTURB targets it) and
 *     DO IT AGAIN's condition is not the constant true) or some GET OUT
 *     targets it;
 *   TWO WEEKS: always (it may run zero times); anything else: always.
 * W0507: the first statement that directly follows an I'LL BE BACK, I WON'T
 * BE BACK, GET OUT or DON'T DISTURB ... in the same block, once per block,
 * in source order; not after an I'LL BE BACK of a sig->legacy function or
 * of a main without GIVE THESE PEOPLE AIR (1.x programs do that, and the
 * legacy tests must stay warning-free).
 * Block nesting is bounded by the parser (E0111), so the walks recurse over
 * blocks but iterate over else-if chains, which are unbounded.
 *
 * M7 (sema.h "M7 FLOW"): SEE YOU AT THE PARTY, the panic statement and a
 * constant-false TRUST ME are terminators too (W0507 after them, never
 * completing); a label - or a labelled loop some goto targets - is never
 * reported as unreachable and makes the code after it reachable again.
 * E0501 and implicit_return are now computed by body_end_reachable: the
 * rules above as a monotone system over statements, blocks and gotos,
 * solved by worklist propagation (iterative, linear). Without labels it
 * gives exactly the M1 / M3 answers. E0516: sema_defer_copies.
 *
 * M9 (decision (b), sema.h "M9 FLOW"): @noreturn. A CALL STATEMENT
 * (`DO IT NOW f(...)`, with or without GET YOUR ASS TO MARS) that calls a
 * `@noreturn` function or extern DIRECTLY by name (`f`, `q.f`; never
 * through a fn value, whose type does not say so) is a terminator like
 * I WON'T BE BACK in every rule above: it never completes (no E0501 after
 * it), W0507 reports the statement after it, and in legacy mode it ends
 * the method like I'LL BE BACK (no W0502). A call inside an expression
 * (`TALK TO THE HAND die()`) changes nothing. The pending defers of the
 * blocks around such a call do not run (the callee leaves the process, as
 * I WON'T BE BACK does). The body of a `@noreturn` function: every
 * I'LL BE BACK in it is E0518 (each one, source order), and E0517 when its
 * end is reachable by the M7 rules (never the legacy ones, whatever the
 * header's shape); E0501 and W0502 are not reported for it.
 *
 * Pass 4 (--std=t1 only), below: the 1.x class-load verdict (W0506).
 */
#include <stdlib.h>
#include <string.h>

#include "sema/sema_internal.h"
#include "util/vec.h"

/* M9: is `st` a call statement whose callee is, by name, a `@noreturn`
 * function or extern? (sema.h "M9 FLOW") */
bool sema_is_noreturn_call(const Stmt *st) {
    const Expr *call, *callee;
    const Symbol *sym;
    if (!st || st->kind != STMT_CALL) return false;
    call = st->call.call;
    if (!call || call->kind != EXPR_CALL || call->call.indirect) return false;
    callee = call->call.callee;
    if (!callee || callee->kind != EXPR_NAME) return false;
    sym = callee->sym;
    return sym && sym->kind == SYM_FUNC && sym->owner && sym->owner->ffi.noreturn &&
           (sym->owner->kind == DECL_FUNC || sym->owner->kind == DECL_EXTERN_FUNC);
}

/* The else-if arm that is the whole else block of `st`, or NULL. */
static const Stmt *else_if_arm(const Stmt *st) {
    const Block *b = &st->if_.else_block;
    if (!st->if_.has_else || vec_len(b->stmts) != 1) return NULL;
    return b->stmts[0]->kind == STMT_IF && b->stmts[0]->if_.is_else_if ? b->stmts[0] : NULL;
}

static bool stmt_terminates(const Stmt *st) {
    if (!st) return false;
    switch (st->kind) {
    case STMT_RETURN:
    case STMT_EXIT: /* M3 (never in a 1.x program) */
    case STMT_PANIC: /* M7 */
        return true;
    case STMT_CALL: /* M9 */
        return sema_is_noreturn_call(st);
    case STMT_IF:
        /* an else-if chain terminates when every arm and the final else do;
         * walked iteratively (the arms nest in the AST, not in the source) */
        for (;;) {
            const Stmt *next;
            if (!st->if_.has_else || !sema_block_terminates(&st->if_.then_block)) return false;
            next = else_if_arm(st);
            if (!next) return sema_block_terminates(&st->if_.else_block);
            st = next;
        }
    default:
        return false;
    }
}

bool sema_block_terminates(const Block *b) {
    size_t i;
    for (i = 0; i < vec_len(b->stmts); i++) {
        if (stmt_terminates(b->stmts[i])) return true;
    }
    return false;
}

/* ---- M3: can complete normally, unreachable code ------------------------------------------------ */

typedef struct Flow {
    Sema *s;
    Map broken;     /* loop Stmt* -> non-NULL: some GET OUT targets it */
    Map continued;  /* loop Stmt* -> non-NULL: some DON'T DISTURB ... targets it */
    bool legacy_returns; /* I'LL BE BACK does not trigger W0507 */
    bool want_unreach;   /* W0507 is enabled: collect the pairs */
    Stmt **unreach; /* vec: pairs (terminator, first unreachable statement) */
    bool noreturn;  /* M9: the function is @noreturn: collect its returns */
    Stmt **returns; /* vec: the I'LL BE BACK statements (E0518) */
} Flow;

static bool const_true(const Expr *c) { return c && c->cv.known && c->cv.bits != 0 && type_is_bool(c->type); }

static bool const_false(const Expr *c) { return c && c->cv.known && c->cv.bits == 0 && type_is_bool(c->type); }

static bool is_jump_terminator(const Flow *fl, const Stmt *st) {
    switch (st->kind) {
    case STMT_RETURN:
        return !fl->legacy_returns;
    case STMT_EXIT:
    case STMT_BREAK:
    case STMT_CONTINUE:
    case STMT_PANIC: /* M7 */
        return true; /* even after E0508 / E0212: the statement still jumps */
    case STMT_GOTO: /* M7: not after E0511 / E0512 / E0513 / E0514 (one cause, one diagnostic) */
        return st->goto_.target != NULL;
    case STMT_ASSERT: /* M7: TRUST ME @I LIED always panics */
        return const_false(st->assert_.cond);
    case STMT_CALL: /* M9: a call statement to a @noreturn function */
        return sema_is_noreturn_call(st);
    default:
        return false;
    }
}

/* M7: a statement control can reach by a goto: a label (even one nothing
 * targets: it marks a deliberate entry point) or a targeted labelled loop.
 * W0507 never reports one, and the code after it is reachable again. */
static bool is_entry_point(const Stmt *st) {
    const LoopInfo *li = NULL;
    switch (st->kind) {
    case STMT_LABEL: return true;
    case STMT_WHILE: li = &st->while_.loop; break;
    case STMT_FOR: li = &st->for_.loop; break;
    case STMT_DO_WHILE: li = &st->do_.loop; break;
    case STMT_FOR_IN: li = &st->for_in.loop; break;
    default: return false;
    }
    return li->label.name && li->target.targeted;
}

/* Every block of the body: record break / continue targets and the W0507
 * candidates (explicit stack of blocks; an else-if arm's else block is
 * just another block on it). */
static void flow_scan(Flow *fl, const Block *body) {
    Arena *a = &fl->s->c->arena;
    const Block **stack = NULL;
    size_t i, j;
    vec_push(a, stack, body);
    while (vec_len(stack)) {
        const Block *b = vec_pop(stack);
        bool reported = false;
        for (i = 0; i < vec_len(b->stmts); i++) {
            Stmt *st = b->stmts[i];
            if (is_entry_point(st)) reported = false; /* M7: reachable again */
            if (fl->want_unreach && !reported && i + 1 < vec_len(b->stmts) && is_jump_terminator(fl, st) &&
                !is_entry_point(b->stmts[i + 1])) {
                vec_push(a, fl->unreach, st);
                vec_push(a, fl->unreach, b->stmts[i + 1]);
                reported = true;
            }
            switch (st->kind) {
            case STMT_RETURN: /* M9: E0518 in a @noreturn function */
                if (fl->noreturn) vec_push(a, fl->returns, st);
                break;
            case STMT_BREAK:
                if (st->jump.target) map_put(&fl->broken, st->jump.target, st);
                break;
            case STMT_CONTINUE:
                if (st->jump.target) map_put(&fl->continued, st->jump.target, st);
                break;
            case STMT_IF:
                vec_push(a, stack, &st->if_.then_block);
                if (st->if_.has_else) vec_push(a, stack, &st->if_.else_block);
                break;
            case STMT_WHILE:
                vec_push(a, stack, &st->while_.body);
                break;
            case STMT_FOR:
                vec_push(a, stack, &st->for_.body);
                break;
            case STMT_DO_WHILE:
                vec_push(a, stack, &st->do_.body);
                break;
            case STMT_FOR_IN: /* M7 */
                vec_push(a, stack, &st->for_in.body);
                break;
            case STMT_SWITCH:
                for (j = 0; j < vec_len(st->switch_.cases); j++) vec_push(a, stack, &st->switch_.cases[j].body);
                break;
            default:
                break; /* a defer's body is one simple statement: nothing to scan */
            }
        }
    }
}

static const char *terminator_phrase(const Stmt *st) {
    switch (st->kind) {
    case STMT_RETURN: return "I'LL BE BACK";
    case STMT_EXIT: return "I WON'T BE BACK";
    case STMT_BREAK: return "GET OUT";
    case STMT_GOTO: return "SEE YOU AT THE PARTY"; /* M7 */
    case STMT_PANIC: return "WHAT THE FUCK DID I DO WRONG";
    case STMT_ASSERT: return "TRUST ME"; /* a constant-false one */
    case STMT_CALL: return "DO IT NOW"; /* M9: a call to a @noreturn function */
    default: return "DON'T DISTURB MY FRIEND HE'S DEAD TIRED";
    }
}

/* M9: `name` / `q.name` of the callee of a @noreturn call statement. */
static const char *noreturn_callee(Sema *s, const Stmt *st) {
    const Expr *callee = st->call.call->call.callee;
    if (callee->qualifier.name) return arena_printf(&s->c->arena, "%s.%s", callee->qualifier.name, callee->sym->name);
    return callee->sym->name;
}

/* qsort order of (terminator, unreachable statement) pairs: the source
 * position of the unreachable statement (distinct for distinct pairs). */
static int cmp_unreach_pair(const void *x, const void *y) {
    const Stmt *const *a = x, *const *b = y;
    uint32_t la = a[1]->span.lo, lb = b[1]->span.lo;
    return la < lb ? -1 : la > lb;
}

/* M9: qsort order of statements by source position. */
static int cmp_stmt_pos(const void *x, const void *y) {
    const Stmt *const *a = x, *const *b = y;
    uint32_t la = (*a)->span.lo, lb = (*b)->span.lo;
    return la < lb ? -1 : la > lb;
}

static void report_unreachable(Flow *fl) {
    DiagEngine *de = &fl->s->c->diag;
    size_t n = vec_len(fl->unreach) / 2, i;
    /* source order of the unreachable statements (flow_scan visits blocks
     * depth-first, siblings in reverse): O(n log n) however many blocks */
    if (n > 1) qsort(fl->unreach, n, 2 * sizeof fl->unreach[0], cmp_unreach_pair);
    for (i = 0; i < n; i++) {
        const Stmt *term = fl->unreach[2 * i], *st = fl->unreach[2 * i + 1];
        Diagnostic *dg;
        if (term->kind == STMT_CALL) { /* M9 */
            const char *name = noreturn_callee(fl->s, term);
            dg = diag_report(de, DIAG_W0507, st->span, "unreachable code after the call to `%s`, a `@noreturn` function",
                             name);
            diag_primary_label(de, dg, "unreachable");
            diag_note(de, dg, term->span, "control never gets past this call: `%s` never returns", name);
        } else {
            dg = diag_report(de, DIAG_W0507, st->span, "unreachable code after `%s`", terminator_phrase(term));
            diag_primary_label(de, dg, "unreachable");
            diag_note(de, dg, term->span, "control never gets past this `%s`", terminator_phrase(term));
        }
        diag_help(de, dg, "remove the dead statements; -Wno-unreachable silences this");
    }
}

/* ---- M7: reachability over the goto graph (sema.h "M7 FLOW") -----------------------------
 *
 * A monotone boolean system, solved as a least fixpoint by worklist
 * propagation (Horn clauses; linear in its size, no recursion):
 *   R(s)     statement s is reachable: OR of "the previous statement of its
 *            block is reachable and can complete normally" (for the first
 *            one: the block's entry, i.e. R of the statement owning the
 *            block; the function body: true) and, for a label or a
 *            labelled loop, R(g) of every goto g resolved to it;
 *   C(s)     s can complete normally, given R(s) (only ever used ANDed with
 *            it): the M3 rules above (if: some branch's end; switch with a
 *            default: some arm's end; while: constant per M3; do-while:
 *            its body's end or a continue, unless the condition is the
 *            constant true, or a break), false for I'LL BE BACK, I WON'T BE
 *            BACK, GET OUT, DON'T DISTURB, SEE YOU AT THE PARTY, the panic
 *            statement and a constant-false TRUST ME; true otherwise;
 *   End(B)   R(last) AND C(last) (empty: the entry).
 * Since a goto only reaches its own or an enclosing block, a block whose
 * entry is unreachable is wholly unreachable in the least fixpoint, which
 * is the intended reading: a goto loop at the end of a typed function is
 * not E0501, a forward goto to a final label is. Without labels End(body)
 * is exactly M3's "can complete normally" of the body (the rules above). LEGACY mode (sig->legacy, implicit_return)
 * keeps the M1 rule instead: only I'LL BE BACK / I WON'T BE BACK, the
 * panic statement and gotos fail to complete; loops, switches, break and
 * continue always complete (so 1.x programs keep their exact W0502s). */
typedef struct Reach {
    Arena *a;
    bool legacy;
    const Flow *fl;
    uint8_t *is_and;    /* vec, per node */
    uint32_t *need;     /* vec: AND nodes: inputs not yet true */
    uint8_t *val;       /* vec */
    uint32_t *efrom;    /* vec: edges */
    uint32_t *eto;
    Map label_node;     /* LabelTarget* -> node + 1 */
    uint32_t *gotos;    /* vec of pairs (goto's R node, index into gtargets) */
    const LabelTarget **gtargets;
} Reach;

#define N_TRUE 0u
#define N_FALSE 1u
#define N_NONE UINT32_MAX

static uint32_t r_node(Reach *r, bool is_and) {
    vec_push(r->a, r->is_and, (uint8_t)is_and);
    vec_push(r->a, r->need, 0u);
    vec_push(r->a, r->val, (uint8_t)0);
    return (uint32_t)vec_len(r->val) - 1;
}

static void r_edge(Reach *r, uint32_t from, uint32_t to) {
    if (from == N_FALSE) return; /* never fires */
    vec_push(r->a, r->efrom, from);
    vec_push(r->a, r->eto, to);
    if (r->is_and[to]) r->need[to]++;
}

/* AND(x, c) with the constants folded. */
static uint32_t r_seq(Reach *r, uint32_t x, uint32_t c) {
    uint32_t n;
    if (c == N_TRUE) return x;
    if (c == N_FALSE || x == N_FALSE) return N_FALSE;
    n = r_node(r, true);
    r_edge(r, x, n);
    r_edge(r, c, n);
    return n;
}

typedef struct RItem {
    const Block *b;
    uint32_t entry;
    uint32_t end_to;    /* node End(b) feeds, or N_NONE */
} RItem;

static const LabelTarget *loop_target(const Stmt *st) {
    const LoopInfo *li;
    switch (st->kind) {
    case STMT_WHILE: li = &st->while_.loop; break;
    case STMT_FOR: li = &st->for_.loop; break;
    case STMT_DO_WHILE: li = &st->do_.loop; break;
    case STMT_FOR_IN: li = &st->for_in.loop; break;
    default: return NULL;
    }
    return li->label.name ? &li->target : NULL;
}

static void r_push(Reach *r, RItem **stack, const Block *b, uint32_t entry, uint32_t end_to) {
    RItem it;
    it.b = b;
    it.entry = entry;
    it.end_to = end_to;
    vec_push(r->a, *stack, it);
}

/* C(st) given its R node; pushes st's blocks. */
static uint32_t r_stmt(Reach *r, const Stmt *st, uint32_t R, RItem **stack) {
    uint32_t c;
    size_t i;
    switch (st->kind) {
    case STMT_RETURN:
    case STMT_EXIT:
    case STMT_PANIC:
        return N_FALSE;
    case STMT_CALL: /* M9: a call statement to a @noreturn function (both modes) */
        return sema_is_noreturn_call(st) ? N_FALSE : N_TRUE;
    case STMT_GOTO:
        if (st->goto_.target_info) {
            vec_push(r->a, r->gotos, R);
            vec_push(r->a, r->gotos, (uint32_t)vec_len(r->gtargets));
            vec_push(r->a, r->gtargets, st->goto_.target_info);
        }
        return N_FALSE;
    case STMT_BREAK:
    case STMT_CONTINUE:
        return r->legacy ? N_TRUE : N_FALSE;
    case STMT_ASSERT:
        return !r->legacy && const_false(st->assert_.cond) ? N_FALSE : N_TRUE;
    case STMT_IF:
        if (!st->if_.has_else) {
            r_push(r, stack, &st->if_.then_block, R, N_NONE);
            return N_TRUE;
        }
        c = r_node(r, false);
        r_push(r, stack, &st->if_.then_block, R, c);
        r_push(r, stack, &st->if_.else_block, R, c); /* an else-if arm is its only statement */
        return c;
    case STMT_SWITCH:
        c = r->legacy || st->switch_.default_index < 0 ? N_TRUE : r_node(r, false);
        for (i = 0; i < vec_len(st->switch_.cases); i++)
            r_push(r, stack, &st->switch_.cases[i].body, R, c == N_TRUE ? N_NONE : c);
        return c;
    case STMT_WHILE:
        r_push(r, stack, &st->while_.body, R, N_NONE);
        return r->legacy || !const_true(st->while_.cond) || map_get(&r->fl->broken, st) ? N_TRUE : N_FALSE;
    case STMT_FOR:
        r_push(r, stack, &st->for_.body, R, N_NONE);
        return N_TRUE;
    case STMT_FOR_IN:
        r_push(r, stack, &st->for_in.body, R, N_NONE);
        return N_TRUE;
    case STMT_DO_WHILE:
        if (r->legacy || map_get(&r->fl->broken, st) || (!const_true(st->do_.cond) && map_get(&r->fl->continued, st))) {
            r_push(r, stack, &st->do_.body, R, N_NONE);
            return N_TRUE;
        }
        if (const_true(st->do_.cond)) {
            r_push(r, stack, &st->do_.body, R, N_NONE);
            return N_FALSE;
        }
        c = r_node(r, false);
        r_push(r, stack, &st->do_.body, R, c);
        return c;
    default:
        return N_TRUE; /* a defer's body runs elsewhere: it never changes reachability */
    }
}

/* Is the end of `body` reachable (legacy: by the M1 rule)? */
static bool body_end_reachable(Sema *s, const Flow *fl, const Block *body, bool legacy) {
    Reach r;
    RItem *stack = NULL;
    uint32_t end, *queue = NULL, *start, *outs;
    size_t i, n, e, qh = 0;
    memset(&r, 0, sizeof r);
    r.a = &s->c->arena;
    r.legacy = legacy;
    r.fl = fl;
    map_init(&r.label_node, r.a);
    (void)r_node(&r, false); /* N_TRUE */
    (void)r_node(&r, false); /* N_FALSE: no inputs, never true */
    end = r_node(&r, false);
    r_push(&r, &stack, body, N_TRUE, end);
    while (vec_len(stack)) {
        RItem it = vec_pop(stack);
        uint32_t prev = it.entry;
        for (i = 0; i < vec_len(it.b->stmts); i++) {
            const Stmt *st = it.b->stmts[i];
            const LabelTarget *lt = st->kind == STMT_LABEL ? &st->label.target : loop_target(st);
            uint32_t R = r_node(&r, false), c;
            r_edge(&r, prev, R);
            if (lt) map_put(&r.label_node, lt, (void *)(uintptr_t)(R + 1u));
            c = r_stmt(&r, st, R, &stack);
            prev = r_seq(&r, R, c);
        }
        if (it.end_to != N_NONE) r_edge(&r, prev, it.end_to);
    }
    for (i = 0; i + 1 < vec_len(r.gotos); i += 2) {
        uintptr_t to = (uintptr_t)map_get(&r.label_node, r.gtargets[r.gotos[i + 1]]);
        if (to) r_edge(&r, r.gotos[i], (uint32_t)(to - 1u));
    }
    /* CSR adjacency, then propagate from N_TRUE */
    n = vec_len(r.val);
    e = vec_len(r.efrom);
    start = ARENA_NEW_ARRAY(r.a, uint32_t, n + 1);
    outs = ARENA_NEW_ARRAY(r.a, uint32_t, e ? e : 1);
    memset(start, 0, (n + 1) * sizeof *start);
    for (i = 0; i < e; i++) start[r.efrom[i] + 1]++;
    for (i = 0; i < n; i++) start[i + 1] += start[i];
    {
        uint32_t *fill = ARENA_NEW_ARRAY(r.a, uint32_t, n + 1);
        memcpy(fill, start, (n + 1) * sizeof *fill);
        for (i = 0; i < e; i++) outs[fill[r.efrom[i]]++] = r.eto[i];
    }
    r.val[N_TRUE] = 1;
    vec_push(r.a, queue, (uint32_t)N_TRUE);
    while (qh < vec_len(queue)) {
        uint32_t u = queue[qh++], k;
        for (k = start[u]; k < start[u + 1]; k++) {
            uint32_t v = outs[k];
            if (r.val[v]) continue;
            if (r.is_and[v] && --r.need[v] > 0) continue;
            r.val[v] = 1;
            vec_push(r.a, queue, v);
        }
    }
    return r.val[end] != 0;
}

/* ---- M7: E0516, the size of the defer expansion (lir.h "M7": lower_defer.c) ----------------
 *
 * One iterative walk with a stack of frames (one per Block, as lowering's
 * scopes). An exit that runs the defers of frames k..top (I'LL BE BACK:
 * k = 0; GET OUT / DON'T DISTURB: k = the loop body's frame; a goto: the
 * frames inside its target block) is a +1 at top and a -1 at k-1 of a
 * difference array along the stack (`add`, folded into the parent when a
 * frame closes), so every defer's count is (the frame's covering exits at
 * close) - (at registration) + 1 (its block end, counted whether or not
 * that end is reachable: an upper bound), plus the backward gotos that
 * re-run it (a per-frame difference array over its defers). O(1) per
 * statement. */
typedef struct DDefer {
    const Stmt *st;
    int64_t base;
    int64_t diff;   /* backward gotos: prefix sums give the extra copies */
    uint64_t w;     /* the deferred statement's length in source bytes */
} DDefer;

typedef struct DFrame {
    const Block *b;
    size_t i;
    int64_t add;
    int64_t pending_neg; /* diff for the next defer registered here */
    DDefer *defs;   /* vec */
    const Block **kids; /* vec: blocks of the current statement still to walk */
    const Stmt *kid_loop; /* the loop whose body kids holds (or NULL) */
} DFrame;

static uint64_t sat_add(uint64_t a, uint64_t b) { return a > UINT64_MAX - b ? UINT64_MAX : a + b; }
static uint64_t sat_mul(uint64_t a, uint64_t b) { return b && a > UINT64_MAX / b ? UINT64_MAX : a * b; }

/* The deferred statement's length in source bytes: from the end of the
 * REMEMBER WHEN phrase to the end of the statement (at least 1). */
static uint64_t defer_weight(const Stmt *st) {
    uint32_t lo = st->defer.kw_span.hi, hi = st->span.hi;
    if (st->defer.body && st->defer.body->span.hi > hi) hi = st->defer.body->span.hi;
    return hi > lo ? (uint64_t)(hi - lo) : 1u;
}

uint64_t sema_defer_copies(Sema *s, const FuncDecl *f, const Stmt **most, uint64_t *bytes, const Stmt **most_bytes) {
    Arena *a = &s->c->arena;
    DFrame *fr = NULL;
    Map loop_frame, block_frame; /* loop Stmt* / Block* -> frame index + 1 */
    uint64_t total = 0, best = 0, wtotal = 0, wbest = 0;
    size_t j;
    if (most) *most = NULL;
    if (most_bytes) *most_bytes = NULL;
    map_init(&loop_frame, a);
    map_init(&block_frame, a);
#define DPUSH(blk, lp)                                                                   \
    do {                                                                                 \
        DFrame nf_;                                                                      \
        memset(&nf_, 0, sizeof nf_);                                                     \
        nf_.b = (blk);                                                                   \
        vec_push(a, fr, nf_);                                                            \
        map_put(&block_frame, (blk), (void *)(uintptr_t)vec_len(fr));                   \
        if (lp) map_put(&loop_frame, (lp), (void *)(uintptr_t)vec_len(fr));              \
    } while (0)
    DPUSH(&f->body, (const Stmt *)NULL);
    while (vec_len(fr)) {
        size_t top = vec_len(fr) - 1;
        DFrame *t = &fr[top];
        const Stmt *st;
        long kk = -1; /* the exit runs the defers of frames kk .. top (-1: none) */
        if (vec_len(t->kids)) {
            const Block *kb = vec_pop(t->kids);
            const Stmt *lp = t->kid_loop;
            DPUSH(kb, lp);
            continue;
        }
        if (t->i == vec_len(t->b->stmts)) { /* close: count its defers */
            int64_t final = t->add, run = 0;
            for (j = 0; j < vec_len(t->defs); j++) {
                int64_t c;
                run += t->defs[j].diff;
                c = final - t->defs[j].base + run + 1;
                if (c < 1) c = 1;
                total = sat_add(total, (uint64_t)c);
                wtotal = sat_add(wtotal, sat_mul((uint64_t)c, t->defs[j].w));
                if (most && (uint64_t)c > best) {
                    best = (uint64_t)c;
                    *most = t->defs[j].st;
                }
                if (most_bytes && sat_mul((uint64_t)c, t->defs[j].w) > wbest) {
                    wbest = sat_mul((uint64_t)c, t->defs[j].w);
                    *most_bytes = t->defs[j].st;
                }
            }
            if (top > 0) fr[top - 1].add += t->add;
            (void)vec_pop(fr);
            continue;
        }
        st = t->b->stmts[t->i++];
        t->kid_loop = NULL;
        switch (st->kind) {
        case STMT_DEFER: {
            DDefer dd;
            dd.st = st;
            dd.base = t->add;
            dd.diff = t->pending_neg;
            dd.w = defer_weight(st);
            t->pending_neg = 0;
            vec_push(a, t->defs, dd);
            break;
        }
        case STMT_RETURN:
            kk = 0;
            break;
        case STMT_BREAK:
        case STMT_CONTINUE: {
            uintptr_t v = st->jump.target ? (uintptr_t)map_get(&loop_frame, st->jump.target) : 0;
            if (v) kk = (long)v - 1; /* from the loop body's frame */
            break;
        }
        case STMT_GOTO: {
            const LabelTarget *lt = st->goto_.target_info;
            uintptr_t tf = lt && lt->block ? (uintptr_t)map_get(&block_frame, lt->block) : 0;
            if (!tf || tf > vec_len(fr)) break;
            if (tf <= top) kk = (long)tf; /* the frames inside the target block */
            if (st->goto_.backward) {
                DFrame *tt = &fr[tf - 1];
                size_t b = lt->defers_before;
                if (b < vec_len(tt->defs)) {
                    tt->defs[b].diff += 1;
                    tt->pending_neg -= 1;
                }
            }
            break;
        }
        case STMT_IF:
            if (st->if_.has_else) vec_push(a, t->kids, &st->if_.else_block);
            vec_push(a, t->kids, &st->if_.then_block);
            break;
        case STMT_SWITCH:
            for (j = vec_len(st->switch_.cases); j-- > 0;) vec_push(a, t->kids, &st->switch_.cases[j].body);
            break;
        case STMT_WHILE:
            vec_push(a, t->kids, &st->while_.body);
            t->kid_loop = st;
            break;
        case STMT_FOR:
            vec_push(a, t->kids, &st->for_.body);
            t->kid_loop = st;
            break;
        case STMT_DO_WHILE:
            vec_push(a, t->kids, &st->do_.body);
            t->kid_loop = st;
            break;
        case STMT_FOR_IN:
            vec_push(a, t->kids, &st->for_in.body);
            t->kid_loop = st;
            break;
        default:
            break;
        }
        if (kk >= 0 && (size_t)kk <= top) {
            fr[top].add += 1;
            if (kk > 0) fr[kk - 1].add -= 1;
        }
    }
#undef DPUSH
    if (bytes) *bytes = wtotal;
    return total;
}

void sema_flow_func(Sema *s, Decl *d) {
    FuncDecl *f = &d->func;
    const FuncSig *sig = f->sig;
    Diagnostic *dg;
    Span at;
    Flow fl;
    f->implicit_return = false;
    memset(&fl, 0, sizeof fl);
    fl.s = s;
    map_init(&fl.broken, &s->c->arena);
    map_init(&fl.continued, &s->c->arena);
    fl.legacy_returns = !sig || sig->legacy;
    fl.want_unreach = diag_is_enabled(&s->c->diag, DIAG_W0507);
    fl.noreturn = d->kind == DECL_FUNC && d->ffi.noreturn; /* M9 (the parser keeps it off main) */
    flow_scan(&fl, &f->body);
    if (fl.noreturn) { /* M9: E0518 for every return, E0517 for a reachable end */
        size_t i, n = vec_len(fl.returns);
        if (n > 1) qsort(fl.returns, n, sizeof fl.returns[0], cmp_stmt_pos);
        for (i = 0; i < n; i++) {
            dg = diag_report(&s->c->diag, DIAG_E0518, fl.returns[i]->span,
                             "`%s` is `@noreturn`, but this `I'LL BE BACK` returns to its caller", sema_func_name(d));
            diag_primary_label(&s->c->diag, dg, "a return statement in a `@noreturn` function");
            diag_note(&s->c->diag, dg, d->ffi.noreturn_span, "`%s` is declared `@noreturn` here", sema_func_name(d));
            diag_help(&s->c->diag, dg, "end the program here instead (`I WON'T BE BACK code`, a panic, or a call to "
                                       "another `@noreturn` function), or remove `@noreturn`");
        }
        if (body_end_reachable(s, &fl, &f->body, false)) {
            at = span_is_none(f->close_span) ? f->open_span : f->close_span;
            dg = diag_report(&s->c->diag, DIAG_E0517, at, "the `@noreturn` function `%s` can reach `HASTA LA VISTA, BABY`",
                             sema_func_name(d));
            diag_primary_label(&s->c->diag, dg, "the end of `%s` is reachable", sema_func_name(d));
            diag_note(&s->c->diag, dg, d->ffi.noreturn_span, "`%s` is declared `@noreturn` here", sema_func_name(d));
            diag_help(&s->c->diag, dg, "end every path with `I WON'T BE BACK code`, a panic (`WHAT THE FUCK DID I DO "
                                       "WRONG`), an endless loop or a call to another `@noreturn` function");
        }
    } else if (d->kind == DECL_FUNC && sig && !sig->legacy && !type_is_void(sig->ret) && !type_is_poison(sig->ret) &&
        body_end_reachable(s, &fl, &f->body, false)) { /* M7: over the goto graph */
        at = span_is_none(f->close_span) ? f->open_span : f->close_span;
        dg = diag_report(&s->c->diag, DIAG_E0501, at,
                         "function `%s` can reach `HASTA LA VISTA, BABY` without returning a value", sema_func_name(d));
        diag_primary_label(&s->c->diag, dg, "the end of `%s` is reachable", sema_func_name(d));
        diag_note(&s->c->diag, dg, f->ret_type ? f->ret_type->span : f->returns_span, "`%s` returns `%s`",
                  sema_func_name(d), type_name(sig->ret));
        diag_help(&s->c->diag, dg, "end every path with `I'LL BE BACK <value>` (or `I WON'T BE BACK`)");
    }
    report_unreachable(&fl);
    if (s->next_defer_id > 0) { /* M7: E0516 (the body's defers were just checked) */
        const Stmt *most = NULL, *most_b = NULL;
        uint64_t nb = 0;
        uint64_t n = sema_defer_copies(s, f, &most, &nb, &most_b);
        if (n > SEMA_MAX_DEFER_COPIES) { /* one error: the copy count first */
            dg = diag_report(&s->c->diag, DIAG_E0516, f->open_span,
                             "the defers of `%s` expand to %llu statements (at most %u)", sema_func_name(d),
                             (unsigned long long)n, (unsigned)SEMA_MAX_DEFER_COPIES);
            diag_primary_label(&s->c->diag, dg, "every exit of this function copies its pending defers");
            if (most)
                diag_note(&s->c->diag, dg, most->defer.kw_span, "this defer is copied most often");
            diag_help(&s->c->diag, dg, "move the cleanup into a function and defer one call, or merge exits");
        } else if (nb > SEMA_MAX_DEFER_BYTES) {
            dg = diag_report(&s->c->diag, DIAG_E0516, f->open_span,
                             "the defers of `%s` expand to %llu bytes of copied statements (at most %u)",
                             sema_func_name(d), (unsigned long long)nb, (unsigned)SEMA_MAX_DEFER_BYTES);
            diag_primary_label(&s->c->diag, dg, "every exit of this function copies its pending defers");
            if (most_b)
                diag_note(&s->c->diag, dg, most_b->defer.kw_span,
                          "this defer's copies weigh most (%llu bytes each)",
                          (unsigned long long)defer_weight(most_b));
            diag_help(&s->c->diag, dg, "move the cleanup into a function and defer one call, or merge exits");
        }
    }
    if (d->kind != DECL_FUNC || !sig || !sig->legacy || type_is_void(sig->ret) || fl.noreturn) return;
    if (!body_end_reachable(s, &fl, &f->body, true)) return; /* M1: sema_block_terminates (M7: + gotos) */
    f->implicit_return = true;
    at = span_is_none(f->close_span) ? f->open_span : f->close_span;
    dg = diag_report(&s->c->diag, DIAG_W0502, at,
                     "method `%s` can reach `HASTA LA VISTA, BABY` without `I'LL BE BACK`: it returns 1 there "
                     "(ArnoldC 1.x behaviour)",
                     sema_func_name(d));
    diag_note(&s->c->diag, dg, f->returns_span, "`%s` returns a value (`GIVE THESE PEOPLE AIR`)", sema_func_name(d));
    diag_help(&s->c->diag, dg, "end the method with `I'LL BE BACK <value>`");
}

/* ==== --std=t1: the 1.x JVM's class-load verdict ================================
 *
 * 1.x (the Scala nodes in legacy-jvm/.../ast/) wrote Java 7 class files with
 * ClassWriter(0) and hand-made stack-map frames, and the JVM's type-checking
 * verifier checks the whole class when it is loaded, before main runs. Every
 * F_FULL frame lists ALL the variables the method's single symbol table holds
 * at that point of code generation as ints, so a variable declared in an if
 * branch or a loop body is listed by a frame that some path reaches with the
 * variable unassigned, and the class is rejected (VerifyError: no output,
 * exit status 1). §1.1 asks --std=t1 to reproduce that statically; this
 * pass replays 1.x's code generation for every method and runs the
 * verifier's rules over it:
 *
 *   code      DeclareIntNode: putVariable (next slot), value, ISTORE.
 *             AssignVariableNode: the chain, ISTORE. Chains fold left; per
 *             step (EqualTo / GreaterThan / And / Or) the exact jumps,
 *             labels and frames of those nodes. ConditionNode: cond, IFEQ F,
 *             then, GOTO C, F: F_FULL(size), else, GOTO C, C: F_SAME.
 *             WhileNode: S: F_FULL(size), cond, IFEQ E, body, GOTO S,
 *             E: F_SAME. CallMethodNode: args, INVOKESTATIC, ISTORE | POP.
 *             ReturnNode: value, (I)RETURN, F_SAME. Methods end with RETURN
 *             or ICONST_1/IRETURN; main with RETURN.
 *   frames    F_FULL n: slots 0..n-1 int, the rest unset. F_SAME(1): the
 *             locals of the previous frame (or of the method's initial
 *             frame: its int parameters; [String[]] for main(String[])).
 *   verifier  straight through the code: a jump must reach its label's frame
 *             with locals assignable to it (unset is only assignable to
 *             unset; an int slot to int or unset; the String[] argument of
 *             main only to unset), falling into a frame likewise, and after
 *             a jump or return the state is the next frame; ILOAD needs an
 *             int; slots and arguments stay under 1.x's visitMaxs(100, 100).
 *   ASM       a second frame at the same bytecode offset (STICK AROUND right
 *             after the end of a block or a return) is an
 *             IllegalStateException in ASM 3.3.1: the jar crashed.
 *   main      every method named `main` had the JVM signature main(String[])
 *             (V): calling it, or returning a value from it, is a VerifyError.
 * The first failure (methods in source order) becomes m->load_failure with
 * W0506; the generated executable then exits 1 before running anything.
 * Pending the frozen jar goldens (§8 M1), this is our reading of the 1.x
 * code generator, as is gen_legacy's jar-safety model.
 */
typedef enum JType { JT_TOP = 0, JT_INT, JT_REF } JType;

typedef enum JInsnKind {
    JI_OP,     /* any instruction without effect on locals or control */
    JI_LOAD,   /* ILOAD slot */
    JI_STORE,  /* ISTORE slot */
    JI_IF,     /* conditional jump to label */
    JI_GOTO,   /* GOTO label */
    JI_RETURN, /* RETURN / IRETURN */
    JI_FRAME   /* the stack-map frame `arg` at this offset (bound to a label) */
} JInsnKind;

typedef struct JInsn {
    JInsnKind kind;
    uint32_t arg;   /* slot, label or frame index */
    Span span;      /* source construct (messages) */
} JInsn;

#define JVM_MAX_LOCALS 100u /* MethodNode / MainMethodNode: visitMaxs(100, 100) */
#define JVM_MAX_STACK 100u

typedef struct JvmSim {
    Sema *s;
    const Decl *fn;
    JInsn *code;          /* vec */
    uint8_t **frames;     /* vec of vec<JType>: frame locals */
    uint32_t *label_frame;/* vec: frame index of each label (UINT32_MAX: unbound) */
    uint8_t *initial;     /* vec<JType>: the method's initial frame */
    Map slots;            /* StrId -> uint32_t * slot */
    StrId *slot_names;    /* vec, by slot */
    Span *slot_spans;     /* vec, by slot */
    uint32_t size;        /* symbol table size: declared names so far */
    Span *frame_spans;    /* vec, by frame: the construct that emitted it */
    bool bytes_since_frame;
    const char *fail;     /* first failure (code generation), or NULL */
    Span fail_span;
    bool fail_scoping;    /* the failure is a variable declared in a block */
} JvmSim;

static void jv_fail(JvmSim *v, Span span, const char *msg) {
    if (v->fail) return;
    v->fail = msg;
    v->fail_span = span;
}

static void jv_emit(JvmSim *v, JInsnKind kind, uint32_t arg, Span span) {
    JInsn in;
    in.kind = kind;
    in.arg = arg;
    in.span = span;
    vec_push(&v->s->c->arena, v->code, in);
    if (kind != JI_FRAME) v->bytes_since_frame = true;
}

static uint32_t jv_label(JvmSim *v) {
    vec_push(&v->s->c->arena, v->label_frame, UINT32_MAX);
    return (uint32_t)vec_len(v->label_frame) - 1;
}

/* visitLabel(label); visitFrame(full ? F_FULL size : F_SAME/F_SAME1). */
static void jv_bind(JvmSim *v, uint32_t label, bool full, Span span) {
    Arena *a = &v->s->c->arena;
    uint8_t *locals = NULL;
    size_t i;
    if (vec_len(v->frames) > 0 && !v->bytes_since_frame) {
        jv_fail(v, span,
                "ASM 3.3.1 could not write the class: two stack-map frames at the same bytecode offset "
                "(`STICK AROUND` right after the end of a block or a return)");
    }
    if (full) {
        for (i = 0; i < v->size; i++) vec_push(a, locals, (uint8_t)JT_INT);
    } else {
        const uint8_t *prev = vec_len(v->frames) ? vec_last(v->frames) : v->initial;
        for (i = 0; i < vec_len(prev); i++) vec_push(a, locals, prev[i]);
    }
    vec_push(a, v->frames, locals);
    vec_push(a, v->frame_spans, span);
    v->label_frame[label] = (uint32_t)vec_len(v->frames) - 1;
    jv_emit(v, JI_FRAME, (uint32_t)vec_len(v->frames) - 1, span);
    v->bytes_since_frame = false;
}

static uint32_t jv_put(JvmSim *v, StrId name, Span span) {
    uint32_t *slot = ARENA_NEW(&v->s->c->arena, uint32_t);
    *slot = v->size++;
    map_put(&v->slots, name, slot);
    vec_push(&v->s->c->arena, v->slot_names, name);
    vec_push(&v->s->c->arena, v->slot_spans, span);
    return *slot;
}

/* Sema wraps operands in EXPR_CONV (e.g. a condition converted to bool);
 * the JVM code is that of the operand itself. */
static const Expr *jv_unconv(const Expr *e) {
    while (e && e->kind == EXPR_CONV) e = e->conv.operand;
    return e;
}

static uint32_t jv_slot(JvmSim *v, const Expr *name) {
    uint32_t *slot = name && name->kind == EXPR_NAME ? (uint32_t *)map_get(&v->slots, name->name.name) : NULL;
    return slot ? *slot : UINT32_MAX; /* sema resolved every name; UINT32_MAX never happens */
}

static void jv_operand(JvmSim *v, const Expr *e) {
    e = jv_unconv(e);
    if (e && e->kind == EXPR_NAME) jv_emit(v, JI_LOAD, jv_slot(v, e), e->span);
    else jv_emit(v, JI_OP, 0, e ? e->span : span_none()); /* SIPUSH */
}

/* One chain step after the accumulated value (EqualToNode, GreaterThanNode,
 * AndNode, OrNode, the arithmetic nodes). */
static void jv_step(JvmSim *v, const ChainStep *st) {
    uint32_t l1, lc;
    switch (st->op) {
    case BIN_EQ: /* op2, IF_ICMPNE ne, 1, GOTO c, ne: FULL, 0, c: SAME1 */
        jv_operand(v, st->operand);
        l1 = jv_label(v);
        lc = jv_label(v);
        jv_emit(v, JI_IF, l1, st->span);
        jv_emit(v, JI_OP, 0, st->span);
        jv_emit(v, JI_GOTO, lc, st->span);
        jv_bind(v, l1, true, st->span);
        jv_emit(v, JI_OP, 0, st->span);
        jv_bind(v, lc, false, st->span);
        return;
    case BIN_GT: /* op2, IF_ICMPGT gt, 0, GOTO c, gt: FULL, 1, GOTO c, c: SAME1 */
        jv_operand(v, st->operand);
        l1 = jv_label(v);
        lc = jv_label(v);
        jv_emit(v, JI_IF, l1, st->span);
        jv_emit(v, JI_OP, 0, st->span);
        jv_emit(v, JI_GOTO, lc, st->span);
        jv_bind(v, l1, true, st->span);
        jv_emit(v, JI_OP, 0, st->span);
        jv_emit(v, JI_GOTO, lc, st->span);
        jv_bind(v, lc, false, st->span);
        return;
    case BIN_LAND: /* IFEQ f, op2, IFEQ f, 1, GOTO c, f: FULL, 0, GOTO c, c: SAME1 */
    case BIN_LOR:  /* IFNE t, op2, IFNE t, 0, GOTO c, t: FULL, 1, GOTO c, c: SAME1 */
        l1 = jv_label(v);
        lc = jv_label(v);
        jv_emit(v, JI_IF, l1, st->span);
        jv_operand(v, st->operand);
        jv_emit(v, JI_IF, l1, st->span);
        jv_emit(v, JI_OP, 0, st->span);
        jv_emit(v, JI_GOTO, lc, st->span);
        jv_bind(v, l1, true, st->span);
        jv_emit(v, JI_OP, 0, st->span);
        jv_emit(v, JI_GOTO, lc, st->span);
        jv_bind(v, lc, false, st->span);
        return;
    default: /* IADD ISUB IMUL IDIV IREM */
        jv_operand(v, st->operand);
        jv_emit(v, JI_OP, 0, st->span);
        return;
    }
}

static void jv_block(JvmSim *v, const Block *b);

static void jv_stmt(JvmSim *v, const Stmt *st) {
    size_t i;
    uint32_t l1, l2;
    switch (st->kind) {
    case STMT_DECL: {
        uint32_t slot = jv_put(v, st->decl.name.name, st->decl.name.span);
        jv_operand(v, st->decl.init);
        jv_emit(v, JI_STORE, slot, st->span);
        return;
    }
    case STMT_ASSIGN:
        if (st->assign.value && st->assign.value->kind == EXPR_CHAIN) {
            const Expr *ch = st->assign.value;
            jv_operand(v, ch->chain.init);
            for (i = 0; i < vec_len(ch->chain.steps); i++) jv_step(v, &ch->chain.steps[i]);
        }
        jv_emit(v, JI_STORE, jv_slot(v, st->assign.target), st->span);
        return;
    case STMT_PRINT:
        jv_emit(v, JI_OP, 0, st->span); /* GETSTATIC System.out */
        for (i = 0; i < vec_len(st->print.args); i++)
            if (st->print.args[i]->kind != EXPR_STRING) jv_operand(v, st->print.args[i]);
        jv_emit(v, JI_OP, 0, st->span); /* println */
        return;
    case STMT_IF:
        jv_operand(v, st->if_.cond);
        l1 = jv_label(v);
        l2 = jv_label(v);
        jv_emit(v, JI_IF, l1, st->span);
        jv_block(v, &st->if_.then_block);
        jv_emit(v, JI_GOTO, l2, st->span);
        jv_bind(v, l1, true,
                st->if_.has_else && !span_is_none(st->if_.else_span) ? st->if_.else_span
                : span_is_none(st->if_.end_span)                     ? st->span
                                                                     : st->if_.end_span);
        if (st->if_.has_else) jv_block(v, &st->if_.else_block);
        jv_emit(v, JI_GOTO, l2, st->span);
        jv_bind(v, l2, false, span_is_none(st->if_.end_span) ? st->span : st->if_.end_span);
        return;
    case STMT_WHILE:
        l1 = jv_label(v);
        l2 = jv_label(v);
        jv_bind(v, l1, true, st->span);
        jv_operand(v, st->while_.cond);
        jv_emit(v, JI_IF, l2, st->span);
        jv_block(v, &st->while_.body);
        jv_emit(v, JI_GOTO, l1, st->span);
        jv_bind(v, l2, false, span_is_none(st->while_.end_span) ? st->span : st->while_.end_span);
        return;
    case STMT_CALL:
        if (st->call.call && st->call.call->kind == EXPR_CALL) {
            const Expr *call = st->call.call;
            const Symbol *fn = call->call.callee ? call->call.callee->sym : NULL;
            for (i = 0; i < vec_len(call->call.args); i++) jv_operand(v, call->call.args[i]);
            if (vec_len(call->call.args) > JVM_MAX_STACK)
                jv_fail(v, call->span, "VerifyError: a call passes more than 100 arguments (1.x's visitMaxs(100, 100))");
            if (fn && fn->name && strcmp(fn->name, "main") == 0)
                jv_fail(v, call->span,
                        "VerifyError: `DO IT NOW main` calls the JVM method main(String[]) without a String[]");
            jv_emit(v, JI_OP, 0, st->span); /* INVOKESTATIC */
            if (st->call.target) jv_emit(v, JI_STORE, jv_slot(v, st->call.target), st->span);
            else if (fn && symbol_returns_value(fn)) jv_emit(v, JI_OP, 0, st->span); /* POP */
        } else {
            jv_emit(v, JI_OP, 0, st->span); /* new Scanner(System.in).nextInt() */
            if (st->call.target) jv_emit(v, JI_STORE, jv_slot(v, st->call.target), st->span);
        }
        return;
    case STMT_RETURN:
        if (st->ret.value) jv_operand(v, st->ret.value);
        jv_emit(v, JI_RETURN, 0, st->span);
        jv_bind(v, jv_label(v), false, st->span);
        return;
    case STMT_ERROR:
        return;
    case STMT_FOR:
    case STMT_DO_WHILE:
    case STMT_BREAK:
    case STMT_CONTINUE:
    case STMT_SWITCH:
    case STMT_EXIT:
    case STMT_FREE:
    case STMT_DEFER: /* M7 */
    case STMT_ASSERT:
    case STMT_PANIC:
    case STMT_GOTO:
    case STMT_LABEL:
    case STMT_FOR_IN:
        return; /* M3 / M4 / M7 forms never reach the --std=t1 replay (E0109) */
    }
}

static void jv_block(JvmSim *v, const Block *b) {
    size_t i;
    for (i = 0; i < vec_len(b->stmts); i++) jv_stmt(v, b->stmts[i]);
}

static const char *jv_type_name(uint8_t t) {
    return t == JT_REF ? "holds main's String[] argument" : "is unassigned";
}

/* The name of slot i for messages. */
static const char *jv_slot_desc(JvmSim *v, uint32_t slot) {
    if (slot < vec_len(v->slot_names) && v->slot_names[slot])
        return arena_printf(&v->s->c->arena, "`%s`", v->slot_names[slot]);
    return arena_printf(&v->s->c->arena, "local slot %u", (unsigned)slot);
}

/* Is the current state assignable to frame `fi`? `jump`: the state is at a
 * jump to it (else: falling into it). Records the first bad slot. */
static bool jv_assignable(JvmSim *v, const uint8_t *state, uint32_t fi, Span span, bool jump) {
    const uint8_t *f = v->frames[fi];
    size_t i, n = vec_len(state) > vec_len(f) ? vec_len(state) : vec_len(f);
    for (i = 0; i < n; i++) {
        uint8_t have = i < vec_len(state) ? state[i] : (uint8_t)JT_TOP;
        uint8_t want = i < vec_len(f) ? f[i] : (uint8_t)JT_TOP;
        const char *name;
        if (want == JT_TOP || have == want) continue;
        name = jv_slot_desc(v, (uint32_t)i);
        /* M8: the frame's line only on failure (it used to be computed,
         * with a column scan, for every frame check) */
        jv_fail(v, span,
                arena_printf(&v->s->c->arena,
                             "VerifyError: %s the stack-map frame of line %u, which lists %s as an int, but %s %s %s",
                             jump ? "this jump reaches" : "the code falls into",
                             (unsigned)(v->s->m->src ? source_line_of(v->s->m->src, v->frame_spans[fi].lo) : 0),
                             name, name,
                             jv_type_name(have), jump ? "here" : "on that path"));
        v->fail_scoping = true;
        return false;
    }
    return true;
}

static void jv_verify(JvmSim *v) {
    Arena *a = &v->s->c->arena;
    uint8_t *state = NULL;
    bool reachable = true;
    size_t i, k;
    for (k = 0; k < vec_len(v->initial); k++) vec_push(a, state, v->initial[k]);
    for (i = 0; i < vec_len(v->code) && !v->fail; i++) {
        const JInsn *in = &v->code[i];
        const uint8_t *f;
        if (in->kind == JI_FRAME) {
            f = v->frames[in->arg];
            if (reachable && !jv_assignable(v, state, in->arg, in->span, false)) return;
            vec_clear(state);
            for (k = 0; k < vec_len(f); k++) vec_push(a, state, f[k]);
            reachable = true;
            continue;
        }
        if (!reachable) {
            jv_fail(v, in->span, "VerifyError: code after a jump or return without a stack-map frame");
            return;
        }
        switch (in->kind) {
        case JI_LOAD:
            if (in->arg >= JVM_MAX_LOCALS) {
                jv_fail(v, in->span, "VerifyError: more than 100 local variables (1.x's visitMaxs(100, 100))");
                return;
            }
            if (in->arg >= vec_len(state) || state[in->arg] != JT_INT) {
                uint8_t have = in->arg < vec_len(state) ? state[in->arg] : (uint8_t)JT_TOP;
                jv_fail(v, in->span,
                        arena_printf(a, "VerifyError: %s is read here on a path where it %s",
                                     jv_slot_desc(v, in->arg), jv_type_name(have)));
                v->fail_scoping = true;
                return;
            }
            break;
        case JI_STORE:
            if (in->arg >= JVM_MAX_LOCALS) {
                jv_fail(v, in->span, "VerifyError: more than 100 local variables (1.x's visitMaxs(100, 100))");
                return;
            }
            while (vec_len(state) <= in->arg) vec_push(a, state, (uint8_t)JT_TOP);
            state[in->arg] = JT_INT;
            break;
        case JI_IF:
        case JI_GOTO:
            if (!jv_assignable(v, state, v->label_frame[in->arg], in->span, true)) return;
            if (in->kind == JI_GOTO) reachable = false;
            break;
        case JI_RETURN:
            reachable = false;
            break;
        default:
            break;
        }
    }
}

/* Replay one function; returns its failure (or NULL). */
static const char *jv_function(Sema *s, const Decl *d, Span *span, bool *scoping) {
    JvmSim v;
    const FuncDecl *f = &d->func;
    bool jvm_main = d->kind == DECL_MAIN || (f->name.name && strcmp(f->name.name, "main") == 0);
    size_t i;
    memset(&v, 0, sizeof v);
    v.s = s;
    v.fn = d;
    map_init(&v.slots, &s->c->arena);
    if (jvm_main) {
        vec_push(&s->c->arena, v.initial, (uint8_t)JT_REF); /* main(String[]) */
    } else {
        for (i = 0; i < vec_len(f->params); i++) vec_push(&s->c->arena, v.initial, (uint8_t)JT_INT);
    }
    if (vec_len(f->params) > JVM_MAX_LOCALS)
        jv_fail(&v, f->open_span, "VerifyError: more than 100 parameters (1.x's visitMaxs(100, 100))");
    if (d->kind == DECL_FUNC && jvm_main && f->returns_value)
        jv_fail(&v, f->returns_span,
                "VerifyError: method `main` returns a value, but 1.x declared every `main` as `void main(String[])`");
    for (i = 0; i < vec_len(f->params); i++) jv_put(&v, f->params[i].name.name, f->params[i].name.span);
    jv_block(&v, &f->body);
    /* MethodNode / MainMethodNode end: RETURN, or ICONST_1 IRETURN */
    if (d->kind == DECL_FUNC && f->returns_value) jv_emit(&v, JI_OP, 0, f->close_span);
    jv_emit(&v, JI_RETURN, 0, f->close_span);
    if (!v.fail) jv_verify(&v);
    *span = v.fail_span;
    *scoping = v.fail_scoping;
    return v.fail;
}

void sema_legacy_verify(Sema *s) {
    AstModule *m = s->m;
    size_t i;
    Diagnostic *dg;
    bool scoping = false;
    if (!s->d.t1 || m->load_failure) return;
    for (i = 0; i < vec_len(m->decls); i++) {
        Span span = span_none();
        const char *why = jv_function(s, m->decls[i], &span, &scoping);
        if (!why) continue;
        m->load_failure = why;
        m->load_failure_span = span_is_none(span) ? m->decls[i]->func.open_span : span;
        break;
    }
    if (!m->load_failure) return;
    dg = diag_report(&s->c->diag, DIAG_W0506, m->load_failure_span,
                     "under --std=t1 this program exits with status 1 before running: ArnoldC 1.x could not run it");
    diag_primary_label(&s->c->diag, dg, "here");
    diag_note(&s->c->diag, dg, span_none(), "%s", m->load_failure);
    if (scoping)
        diag_help(&s->c->diag, dg,
                  "the default dialect runs this program; for --std=t1 (and the 1.x jar), declare every variable at "
                  "the top of its method, before its first `BECAUSE I'M GOING TO SAY PLEASE` or `STICK AROUND`");
    else
        diag_help(&s->c->diag, dg, "the default dialect runs this program");
}
