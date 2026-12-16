/* lower_defer.c - M7: lexical scopes, REMEMBER WHEN I SAID I'D KILL YOU
 * LAST (defer), SEE YOU AT THE PARTY (goto) and LET'S PARTY labels (lir.h
 * "M7 LOWERING CONTRACT"; §3.1 lower_defer.c).
 *
 * LIR has no defer node. A STMT_DEFER emits nothing where it stands: it is
 * registered in the innermost open scope (one per Block being lowered:
 * function body, if / else branches, loop bodies of every kind, case
 * bodies). At every exit from a scope its pending deferred statements are
 * lowered AGAIN at that point (Zig-style duplication), so every operand,
 * arguments included, is evaluated at exit time:
 *   block end      the block's own defers, when its end is reachable (the
 *                  last LStmt is not a return / jump / exit / panic)
 *   I'LL BE BACK   every open scope (lower.c lower_return: the value is in
 *                  a temp first)
 *   GET OUT / DON'T DISTURB (plain or labelled): every scope from the
 *                  innermost up to and including the target loop's body
 *   SEE YOU AT THE PARTY: every scope nested in the target's block, then,
 *                  for a backward jump, the target block's defers that were
 *                  registered after the label (defers_before ..), LIFO
 * Innermost scope first, last registered first within a scope. Never on I
 * WON'T BE BACK, a panic, a failed TRUST ME or a run-time check: those end
 * the process (LS_EXIT / LS_PANIC / LS_CHECK, §4.5).
 *
 * Cost: each exit costs the copies it makes plus the scopes it walks
 * (bounded by the block nesting, MAX_BLOCK_DEPTH). A deferred statement
 * never contains an exit or another defer (sema S66), so expansion never
 * nests; nothing here recurses. The number of copies per function is
 * bounded by sema (E0516): at most SEMA_MAX_DEFER_COPIES (100,000) copies
 * and SEMA_MAX_DEFER_BYTES (3,000,000) copied source bytes, so the work and
 * the C are linear in a bounded size (200 defers x 200 exits = 40,200
 * copies, ~1.3 MB copied, ~14 MB of C). An exit with no
 * pending defer emits exactly the M6 LIR (Lowerer.ndefers == 0 short-cuts).
 */
#include <string.h>

#include "lir/lower_internal.h"

static Arena *arena(Lowerer *L) { return &L->c->arena; }

void lower_scope_push(Lowerer *L, const Block *b) {
    LScope sc;
    sc.block = b;
    sc.defers = NULL;
    vec_push(arena(L), L->scopes, sc);
}

bool lower_ends_in_terminator(const Lowerer *L) {
    size_t n = vec_len(L->fn->body);
    const LStmt *last;
    if (!n) return false;
    last = L->fn->body[n - 1];
    switch (last->kind) {
    case LS_RETURN: case LS_JUMP: case LS_EXIT: case LS_PANIC:
        return true;
    case LS_CALL: /* M9: a direct call to a @noreturn function never comes back */
        return last->call.callee && last->call.callee->noreturn;
    default:
        return false;
    }
}

/* ---- temp sharing between the copies of one defer ---------------------------
 * Every copy of a deferred statement is lowered afresh, so it creates its
 * own temps; they are dead once the copy is done (a deferred statement is
 * one simple statement: nothing outside it reads its temps). C compilers
 * handle tens of thousands of function-wide locals badly (clang's SROA is
 * quadratic in them: 200 defers x 200 exits would cost minutes at -O2),
 * so every copy after the first is rewritten to use the FIRST copy's temps
 * (same number, types and sema types by construction) and the temps it
 * made are dropped again. A temp may then be assigned once per copy, which
 * is fine: temps are function-wide, zero-initialised C locals (LS_SET_TEMP
 * in lir.h) and the copies never overlap. */
typedef struct TempRange {
    LTempId lo;
    uint32_t n;
} TempRange;

/* Rewrite temp t in [from, from + n) to to + (t - from). */
static void remap_id(LTempId *t, LTempId from, uint32_t n, LTempId to) {
    if (*t >= from && *t < from + n) *t = to + (*t - from);
}

static void remap_expr(Lowerer *L, LExpr *root, LTempId from, uint32_t n, LTempId to) {
    LExpr **stack = NULL;
    size_t k;
    if (!root) return;
    vec_push(&L->c->scratch, stack, root);
    while (vec_len(stack)) {
        LExpr *e = stack[vec_len(stack) - 1];
        vec_truncate(stack, vec_len(stack) - 1);
        if (!e) continue;
        switch (e->kind) {
        case LE_TEMP: remap_id(&e->temp, from, n, to); break;
        case LE_ADDR:
            if (e->addr.base == LADDR_TEMP) remap_id(&e->addr.id, from, n, to);
            break;
        case LE_UNARY: case LE_ARRAY_ELEMS: vec_push(&L->c->scratch, stack, e->un.a); break;
        case LE_BINARY:
            vec_push(&L->c->scratch, stack, e->bin.a);
            vec_push(&L->c->scratch, stack, e->bin.b);
            break;
        case LE_CONV: vec_push(&L->c->scratch, stack, e->conv.a); break;
        case LE_PTR_ADD:
            vec_push(&L->c->scratch, stack, e->ptr_add.p);
            vec_push(&L->c->scratch, stack, e->ptr_add.i);
            break;
        case LE_LOAD: vec_push(&L->c->scratch, stack, e->load.p); break;
        case LE_FIELD: vec_push(&L->c->scratch, stack, e->field.agg); break;
        case LE_MAKE_SLICE:
            vec_push(&L->c->scratch, stack, e->make_slice.ptr);
            vec_push(&L->c->scratch, stack, e->make_slice.len);
            break;
        case LE_ARRAY_LIT:
            for (k = 0; k < vec_len(e->array_lit.elems); k++) vec_push(&L->c->scratch, stack, e->array_lit.elems[k]);
            break;
        case LE_FIELD_ADDR: vec_push(&L->c->scratch, stack, e->field_addr.p); break;
        case LE_RECORD_LIT:
            for (k = 0; k < vec_len(e->record_lit.inits); k++)
                vec_push(&L->c->scratch, stack, e->record_lit.inits[k].value);
            break;
        case LE_INT: case LE_LOCAL: case LE_FLOAT: case LE_GLOBAL: case LE_ZERO: case LE_STRLIT: case LE_FUNC:
        case LE_VA_LIST:
            break;
        }
    }
}

static void remap_stmt(Lowerer *L, LStmt *s, LTempId from, uint32_t n, LTempId to) {
    size_t k;
#define RX(x) remap_expr(L, (x), from, n, to)
    switch (s->kind) {
    case LS_PRINT_STR: case LS_PRINT_NEWLINE: case LS_LABEL: case LS_JUMP: case LS_VA_START: case LS_VA_END:
    case LS_VA_COPY: case LS_VA_END_COPY:
        break;
    case LS_PRINT_INT: RX(s->print_int.value); break;
    case LS_RETURN: RX(s->ret.value); break;
    case LS_SET_TEMP:
        remap_id(&s->set_temp.dst, from, n, to);
        RX(s->set_temp.value);
        break;
    case LS_SET_LOCAL: RX(s->set_local.value); break;
    case LS_CALL:
        remap_id(&s->call.dst, from, n, to);
        RX(s->call.callee_value);
        for (k = 0; k < vec_len(s->call.args); k++) RX(s->call.args[k]);
        break;
    case LS_READ_INT: remap_id(&s->read_int.dst, from, n, to); break;
    case LS_BRANCH: RX(s->branch.cond); break;
    case LS_PANIC: RX(s->panic.value); break;
    case LS_PRINT_FLOAT: RX(s->print_float.value); break;
    case LS_SET_GLOBAL: RX(s->set_global.value); break;
    case LS_SWITCH: RX(s->sw.value); break;
    case LS_EXIT: RX(s->exit_.code); break;
    case LS_STORE:
        RX(s->store.ptr);
        RX(s->store.value);
        break;
    case LS_CHECK:
        RX(s->check.a);
        RX(s->check.b);
        RX(s->check.c);
        break;
    case LS_ALLOC:
        remap_id(&s->alloc.dst, from, n, to);
        RX(s->alloc.count);
        break;
    case LS_FREE: RX(s->free_.ptr); break;
    case LS_PRINT_PTR: RX(s->print_ptr.value); break;
    case LS_PRINT_BYTES: RX(s->print_bytes.value); break;
    case LS_VA_ARG: remap_id(&s->va.dst, from, n, to); break;
    }
#undef RX
}

/* Do temps [a, a + n) and [b, b + n) have the same types? */
static bool same_temps(const LFunc *f, LTempId a, LTempId b, uint32_t n) {
    uint32_t k;
    for (k = 0; k < n; k++)
        if (f->temp_types[a + k] != f->temp_types[b + k] || f->temp_stys[a + k] != f->temp_stys[b + k]) return false;
    return true;
}

/* Lower one copy of the deferred statement d, sharing the temps of its
 * first copy. */
static void lower_copy(Lowerer *L, const Stmt *d) {
    LFunc *f = L->fn;
    size_t body0 = vec_len(f->body), i;
    LTempId t0;
    uint32_t n;
    TempRange *first;
    if (vec_len(f->temp_types) == 0) {
        /* slot 0 (no temp) first, as lir_new_temp makes it */
        const struct Type *none = NULL;
        vec_push(&L->c->arena, f->temp_types, LT_VOID);
        vec_push(&L->c->arena, f->temp_stys, none);
    }
    t0 = (LTempId)vec_len(f->temp_types);
    lower_stmt(L, d->defer.body);
    n = (uint32_t)(vec_len(f->temp_types) - t0);
    if (!L->defer_temps.arena) map_init(&L->defer_temps, &L->c->arena);
    first = (TempRange *)map_get(&L->defer_temps, d);
    if (!first) {
        first = ARENA_NEW(&L->c->arena, TempRange);
        first->lo = t0;
        first->n = n;
        map_put(&L->defer_temps, d, first);
        return;
    }
    if (n == 0 || first->n != n || !same_temps(f, first->lo, t0, n)) return; /* keep its own */
    {
        ArenaMark mk = arena_mark(&L->c->scratch);
        for (i = body0; i < vec_len(f->body); i++) remap_stmt(L, f->body[i], t0, n, first->lo);
        arena_reset_to(&L->c->scratch, mk);
    }
    vec_truncate(f->temp_types, t0);
    vec_truncate(f->temp_stys, t0);
}

/* Lower the deferred statements defers[lo .. n) of one scope, last first.
 * A deferred I WON'T BE BACK / panic ends the process, so the copies after
 * it would be dead code: they are left out. Returns false when it stopped
 * there. */
static bool run_scope(Lowerer *L, const LScope *sc, size_t lo) {
    size_t j = vec_len(sc->defers);
    while (j > lo) {
        const Stmt *d = sc->defers[--j];
        if (diag_should_stop(&L->c->diag)) return false;
        if (!d->defer.body) {
            lower_ice(L, d->span, "defer without a statement (sema guarantee S66)");
            continue;
        }
        lower_copy(L, d);
        if (lower_ends_in_terminator(L)) return false;
    }
    return true;
}

bool lower_defers_pending(Lowerer *L, size_t base) {
    size_t i;
    if (!L->ndefers) return false;
    for (i = vec_len(L->scopes); i > base; i--)
        if (vec_len(L->scopes[i - 1].defers)) return true;
    return false;
}

void lower_run_defers(Lowerer *L, size_t base) {
    size_t i;
    if (!L->ndefers) return;
    for (i = vec_len(L->scopes); i > base; i--) {
        LScope copy = L->scopes[i - 1]; /* no pointer into the vec */
        if (!run_scope(L, &copy, 0)) return;
    }
}

void lower_scope_pop(Lowerer *L) {
    size_t n = vec_len(L->scopes);
    LScope *sc;
    if (!n) {
        lower_ice(L, span_none(), "scope stack underflow");
        return;
    }
    sc = &L->scopes[n - 1];
    if (vec_len(sc->defers) && !lower_ends_in_terminator(L) && !diag_should_stop(&L->c->diag)) {
        LScope copy = *sc; /* lowering a deferred statement never pushes a
                              scope, but keep no pointer into the vec */
        run_scope(L, &copy, 0);
    }
    L->ndefers -= vec_len(L->scopes[n - 1].defers);
    vec_truncate(L->scopes, n - 1);
}

void lower_defer_stmt(Lowerer *L, const Stmt *s) {
    size_t n = vec_len(L->scopes);
    if (!n || !s->defer.body) {
        lower_ice(L, s->span, "defer outside a block or without a statement (sema guarantee S66)");
        return;
    }
    vec_push(arena(L), L->scopes[n - 1].defers, s);
    L->ndefers++;
}

/* The LLabelId of a goto target, created on first use (a forward goto
 * reaches it before its LET'S PARTY is lowered). */
static LLabelId label_of(Lowerer *L, const LabelTarget *t) {
    void *v = NULL;
    LLabelId id;
    if (!L->labels.arena) map_init(&L->labels, arena(L));
    if (map_get_ex(&L->labels, t, &v)) return (LLabelId)(uintptr_t)v;
    id = lir_new_label(L->fn);
    map_put(&L->labels, t, (void *)(uintptr_t)id);
    return id;
}

void lower_label_stmt(Lowerer *L, const Stmt *s) {
    /* an untargeted label lowers to nothing: an unused C label breaks
     * -Wall -Werror */
    if (s->label.target.targeted) lower_emit_label(L, s->span, label_of(L, &s->label.target));
}

void lower_loop_goto_label(Lowerer *L, const LoopInfo *li, Span span) {
    if (li->label.name && li->target.targeted) lower_emit_label(L, span, label_of(L, &li->target));
}

void lower_goto(Lowerer *L, const Stmt *s) {
    const LabelTarget *t = s->goto_.target_info;
    size_t j;
    if (!t || !t->targeted || !t->block) {
        lower_ice(L, s->span, "goto without a resolved target (sema guarantee S70)");
        return;
    }
    if (L->ndefers) {
        /* the scope holding the label: the goto's own block or one that
         * encloses it (S70), so it is on the stack */
        for (j = vec_len(L->scopes); j > 0; j--)
            if (L->scopes[j - 1].block == t->block) break;
        if (j == 0) {
            lower_ice(L, s->span, "goto target block is not an enclosing block (sema guarantee S70)");
            return;
        }
        /* leave every scope nested in the target block, innermost first */
        lower_run_defers(L, j);
        /* a backward jump also leaves the region of the target block's
         * defers registered after the label */
        if (s->goto_.backward && !lower_ends_in_terminator(L)) {
            LScope copy = L->scopes[j - 1];
            run_scope(L, &copy, t->defers_before);
        }
    }
    lower_emit_jump(L, s->span, label_of(L, t));
}
