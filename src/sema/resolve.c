/* resolve.c - pass 1: collect every method and the main block before any
 * body is checked, so calls may target methods declared later (1.x stored
 * every method signature first, RootNode.storeMethodSignatures).
 *
 *   - the first IT'S SHOWTIME becomes m->main; each later one is E0204
 *     (1.x produced a class file that failed to load);
 *   - each method gets a SYM_FUNC (index = its position in m->decls); a
 *     second method with the same name is E0203 (1.x: invalid class file)
 *     and stays out of the function namespace, but keeps its own symbol so
 *     its body is still checked;
 *   - no main: a void method named `main` is the entry point (W0505, as
 *     1.x); otherwise W0504 (t1: the program exits 1, as 1.x did);
 *   - --std=t1: a method named `main` next to IT'S SHOWTIME is E0203.
 *
 * M3:
 *   - every function (and main) gets a FuncSig built from its header
 *     (sema.h PASSES 1): untyped parameters i32, bare GIVE THESE PEOPLE AIR
 *     i32, none or `void` TY_VOID; `void` as a parameter type E0307; main's
 *     GIVE type must be i32 (E0309). `legacy`: a multi-line header with
 *     every parameter untyped and no return type written (main: no GIVE
 *     line).
 *   - every top-level HEY CHRISTMAS TREE / ICE TO SEE YOU gets a SYM_GLOBAL
 *     / SYM_CONST in the module scope (E0201 for two with one name, W0205
 *     next to a function of that name), so top-level names are
 *     order-independent.
 *   - pass 1b (sema_check_globals): every top-level declaration after the
 *     constants its initialiser mentions, otherwise in source order (an
 *     iterative depth-first search over the names each initialiser
 *     mentions; a cycle between constants is E0213); a global's
 *     initialiser is a constant expression too.
 */
#include <string.h>

#include "sema/sema_internal.h"
#include "util/vec.h"

Symbol *sema_lookup_func(const Sema *s, StrId name) {
    if (!name) return NULL;
    return (Symbol *)map_get(&s->funcs, name);
}

void sema_warn_shadows_func(Sema *s, const Ident *name, const char *what) {
    Symbol *fn = sema_lookup_func(s, name->name);
    Diagnostic *dg;
    if (!fn) return;
    dg = diag_report(&s->c->diag, DIAG_W0205, name->span, "`%s` has the same name as a method", name->name);
    diag_primary_label(&s->c->diag, dg, "%s", what);
    diag_note(&s->c->diag, dg, fn->decl_span, "method `%s` declared here", name->name);
    diag_help(&s->c->diag, dg,
              "methods and variables live in separate namespaces, so `DO IT NOW %s` still calls the method; "
              "rename one of them to avoid confusion",
              name->name);
}

static void collect_main(Sema *s, Decl *d) {
    AstModule *m = s->m;
    d->func.sym = NULL;
    if (m->main) {
        Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0204, d->func.open_span, "MORE THAN ONE IT'S SHOWTIME");
        diag_primary_label(&s->c->diag, dg, "second main");
        diag_label(&s->c->diag, dg, m->main->func.open_span, "first `IT'S SHOWTIME` here");
        diag_help(&s->c->diag, dg, "a program has exactly one `IT'S SHOWTIME` block; turn the others into methods");
        return;
    }
    m->main = d;
}

static void collect_func(Sema *s, Decl *d, uint32_t index) {
    FuncDecl *f = &d->func;
    Symbol *sym, *prev;
    sym = ARENA_NEW(&s->c->arena, Symbol);
    sym->kind = SYM_FUNC;
    sym->name = f->name.name;
    sym->decl_span = f->name.span;
    sym->index = index;
    sym->scope_id = 0;
    sym->owner = d;
    f->sym = sym;
    if (!f->name.name) return; /* only after a parse error */
    prev = sema_lookup_func(s, f->name.name);
    if (prev) {
        Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0203, f->name.span, "DUPLICATE METHOD: %s", f->name.name);
        diag_primary_label(&s->c->diag, dg, "second method named `%s`", f->name.name);
        diag_note(&s->c->diag, dg, prev->decl_span, "`%s` first declared here", f->name.name);
        diag_help(&s->c->diag, dg, "methods cannot be overloaded; rename one of them");
        return;
    }
    map_put(&s->funcs, f->name.name, sym);
}

/* No IT'S SHOWTIME. 1.x compiled every method named `main` with the JVM
 * signature main(String[]) (SymbolTable.getMethodDescription), so a void
 * method `main` was the program's entry point: it becomes m->legacy_entry
 * (W0505), in both dialects. Otherwise the program has no entry: W0504, the
 * executable does nothing in the default dialect; under --std=t1 it exits 1
 * like `java X` ("Main method not found"), or, for a value-returning `main`
 * (an IRETURN in a void JVM method), like the VerifyError the class got. */
static void resolve_entry(Sema *s) {
    AstModule *m = s->m;
    Symbol *fn = sema_lookup_func(s, intern_cstr(&s->c->strs, "main"));
    Diagnostic *dg;
    if (fn && !fn->owner->func.returns_value) {
        m->legacy_entry = fn->owner;
        dg = diag_report(&s->c->diag, DIAG_W0505, fn->decl_span,
                         "no `IT'S SHOWTIME`: method `main` is the entry point (ArnoldC 1.x behaviour)");
        diag_primary_label(&s->c->diag, dg, "the program starts here");
        if (vec_len(fn->owner->func.params) > 0)
            diag_note(&s->c->diag, dg, span_none(), "its parameters start at 0");
        diag_help(&s->c->diag, dg, "write the program's main block as `IT'S SHOWTIME` ... `YOU HAVE BEEN TERMINATED`");
        return;
    }
    if (vec_len(m->decls) == 0) return;
    if (s->d.t1) {
        dg = diag_report(&s->c->diag, DIAG_W0504, m->decls[0]->func.open_span,
                         "no `IT'S SHOWTIME`: under --std=t1 the program exits with status 1, as ArnoldC 1.x did");
        diag_help(&s->c->diag, dg, "add `IT'S SHOWTIME` ... `YOU HAVE BEEN TERMINATED`");
        m->load_failure = fn ? "VerifyError: method `main` returns a value, but 1.x declared every `main` as "
                               "`void main(String[])`"
                             : "Main method not found (the program has no `IT'S SHOWTIME`)";
        m->load_failure_span = fn ? fn->decl_span : m->decls[0]->func.open_span;
        return;
    }
    dg = diag_report(&s->c->diag, DIAG_W0504, m->decls[0]->func.open_span,
                     "no `IT'S SHOWTIME`: the program does nothing");
    if (fn) diag_note(&s->c->diag, dg, fn->decl_span, "method `main` returns a value, so it is not an entry point");
    diag_help(&s->c->diag, dg, "add `IT'S SHOWTIME` ... `YOU HAVE BEEN TERMINATED`");
}

/* --std=t1: a method named `main` next to IT'S SHOWTIME. 1.x emitted both as
 * the JVM method main(String[]), a duplicate the JVM rejected when loading
 * the class, so t1 reports it like any duplicate method (E0203). The
 * default dialect mangles a user method `main` like any other name. */
static void check_main_clash(Sema *s) {
    Symbol *fn = sema_lookup_func(s, intern_cstr(&s->c->strs, "main"));
    Diagnostic *dg;
    if (!s->d.t1 || !s->m->main || !fn) return;
    dg = diag_report(&s->c->diag, DIAG_E0203, fn->decl_span, "DUPLICATE METHOD: main");
    diag_primary_label(&s->c->diag, dg, "a method named `main`");
    diag_note(&s->c->diag, dg, s->m->main->func.open_span,
              "ArnoldC 1.x compiled `IT'S SHOWTIME` as the JVM method main(String[]) as well, and the class failed "
              "to load");
    diag_help(&s->c->diag, dg, "rename the method; the default dialect accepts a method named `main`");
}

/* ---- M3: signatures ------------------------------------------------------------------- */

static void t1_reject_decl(Sema *s, Span span, const char *what) {
    Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0109, span, "%s is not part of ArnoldC 1.x (--std=t1)", what);
    diag_primary_label(&s->c->diag, dg, "not available under --std=t1");
    diag_help(&s->c->diag, dg, "the default dialect accepts it");
}

static void build_sig(Sema *s, Decl *d) {
    FuncDecl *f = &d->func;
    FuncSig *sig = ARENA_NEW(&s->c->arena, FuncSig);
    size_t i, n = vec_len(f->params);
    const Type **ps = n ? ARENA_NEW_ARRAY(&s->c->arena, const Type *, n) : NULL;
    bool typed = false;
    for (i = 0; i < n; i++) {
        Param *p = &f->params[i];
        if (p->type) {
            typed = true;
            if (s->t1_guard) t1_reject_decl(s, p->type->span, "a typed parameter");
            ps[i] = sema_value_type(s, p->type, "a parameter");
        } else {
            ps[i] = s->t_int;
        }
    }
    sig->params = ps;
    sig->nparams = (uint32_t)n;
    if (!f->returns_value) {
        sig->ret = s->t_void;
    } else if (!f->ret_type) {
        sig->ret = s->t_int; /* bare GIVE THESE PEOPLE AIR: int */
    } else {
        const Type *t = sema_type_expr(s, f->ret_type);
        if (s->t1_guard) t1_reject_decl(s, f->ret_type->span, "a typed result");
        sig->ret = t ? t : s->t_poison;
    }
    if (d->kind == DECL_MAIN) {
        if (s->t1_guard && f->returns_value) t1_reject_decl(s, f->returns_span, "`GIVE THESE PEOPLE AIR` in `IT'S SHOWTIME`");
        if (f->returns_value && !type_is_poison(sig->ret) && sig->ret != s->t_int) {
            Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0309, f->ret_type ? f->ret_type->span : f->returns_span,
                                         "`IT'S SHOWTIME` can only `GIVE THESE PEOPLE AIR i32`, not `%s`",
                                         type_name(sig->ret));
            diag_primary_label(&s->c->diag, dg, "the program's exit status is an `i32`");
            diag_help(&s->c->diag, dg, "write `GIVE THESE PEOPLE AIR i32` (or drop the line: the program exits 0)");
            sig->ret = s->t_int;
        }
        sig->legacy = !f->returns_value;
    } else {
        sig->legacy = f->header != FUNC_HEADER_COMPACT && !typed && !f->ret_type;
    }
    f->sig = sig;
    if (f->sym) f->sym->sig = sig;
}

/* ---- M3: globals and constants -------------------------------------------------------- */

static void collect_globals(Sema *s) {
    AstModule *m = s->m;
    size_t i;
    for (i = 0; i < vec_len(m->globals); i++) {
        Decl *g = m->globals[i];
        VarDecl *v = &g->var;
        Symbol *sym, *prev;
        if (g->kind != DECL_VAR) continue;
        if (s->t1_guard)
            t1_reject_decl(s, g->span, v->is_const ? "`ICE TO SEE YOU`" : "a global variable (top-level `HEY CHRISTMAS TREE`)");
        sym = ARENA_NEW(&s->c->arena, Symbol);
        sym->kind = v->is_const ? SYM_CONST : SYM_GLOBAL;
        sym->name = v->name.name;
        sym->decl_span = v->name.span;
        sym->index = (uint32_t)i;
        sym->scope_id = 0;
        sym->owner = g;
        sym->var = v;
        v->sym = sym;
        if (!v->name.name) continue; /* only after a parse error */
        prev = scope_lookup_local(s->module_scope, v->name.name);
        if (prev) {
            Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0201, v->name.span, "DUPLICATE VARIABLE: %s", v->name.name);
            diag_note(&s->c->diag, dg, prev->decl_span, "`%s` first declared here", v->name.name);
            continue;
        }
        scope_insert(s->module_scope, sym);
        sema_warn_shadows_func(s, &v->name, v->is_const ? "constant declared here" : "global variable declared here");
    }
}

void sema_collect(Sema *s) {
    AstModule *m = s->m;
    size_t i;
    m->main = NULL;
    m->legacy_entry = NULL;
    m->load_failure = NULL;
    m->load_failure_span = span_none();
    for (i = 0; i < vec_len(m->decls); i++) {
        Decl *d = m->decls[i];
        d->func.locals = NULL;
        d->func.implicit_return = false;
        if (d->kind == DECL_MAIN) collect_main(s, d);
        else collect_func(s, d, (uint32_t)i);
    }
    for (i = 0; i < vec_len(m->decls); i++) build_sig(s, m->decls[i]);
    if (m->main) check_main_clash(s);
    else resolve_entry(s);
    collect_globals(s);
}

/* The top-level constants an initialiser mentions (by name, in the module
 * scope), each with the span of its first mention; walked with an explicit
 * stack. */
typedef struct ConstRef {
    uint32_t index; /* AstModule.globals position */
    Span span;
} ConstRef;

static ConstRef *const_refs(Sema *s, Expr *root) {
    Arena *a = &s->c->arena;
    Expr **stack = NULL;
    ConstRef *refs = NULL;
    size_t i;
    if (root) vec_push(a, stack, root);
    while (vec_len(stack)) {
        Expr *e = vec_pop(stack);
        if (!e) continue;
        switch (e->kind) {
        case EXPR_NAME: {
            Symbol *sym = e->name.name ? scope_lookup_local(s->module_scope, e->name.name) : NULL;
            bool dup = false;
            if (!sym || sym->kind != SYM_CONST) break;
            for (i = 0; i < vec_len(refs); i++) dup = dup || refs[i].index == sym->index;
            if (!dup) {
                ConstRef r;
                r.index = sym->index;
                r.span = e->span;
                vec_push(a, refs, r);
            }
            break;
        }
        case EXPR_UNARY:
            vec_push(a, stack, e->unary.operand);
            break;
        case EXPR_BINARY:
            vec_push(a, stack, e->binary.rhs);
            vec_push(a, stack, e->binary.lhs);
            break;
        case EXPR_TERNARY:
            vec_push(a, stack, e->ternary.else_);
            vec_push(a, stack, e->ternary.then_);
            vec_push(a, stack, e->ternary.cond);
            break;
        case EXPR_CAST:
            vec_push(a, stack, e->cast.operand);
            break;
        case EXPR_CONV:
            vec_push(a, stack, e->conv.operand);
            break;
        case EXPR_CALL:
            for (i = vec_len(e->call.args); i-- > 0;) vec_push(a, stack, e->call.args[i]);
            break;
        default:
            break;
        }
    }
    return refs;
}

/* Check one constant or global declaration at top level. */
static void check_global_decl(Sema *s, Decl *g) {
    VarDecl *v = &g->var;
    Symbol *sym = v->sym;
    const Type *T = NULL;
    Target t;
    bool bad = false;
    if (v->type) {
        T = sema_value_type(s, v->type, v->is_const ? "a constant" : "a global variable");
        bad = type_is_poison(T);
    }
    memset(&t, 0, sizeof t);
    t.kind = TGT_INIT;
    t.type = T;
    t.span = v->type ? v->type->span : v->name.span;
    if (v->init && !bad) {
        const Type *it = sema_const_expr(s, &v->init, T ? &t : NULL);
        if (!T || type_is_poison(it)) T = it;
    } else if (!T) {
        T = s->t_int; /* no type, no initialiser: int, zero */
    }
    if (sym) sym->type = T ? T : s->t_poison;
}

/* E0213 for one strongly connected component of constants (cycle members
 * marked by comp[] == cid), found when its root `u` is finished: a
 * breadth-first search from u inside the component finds a shortest cycle
 * through u, which the message names (at most CYCLE_SHOWN names: one
 * diagnostic per component however large, linear time overall). `queue`
 * and `parent` are scratch arrays of n entries; `seen` holds stamps. */
#define CYCLE_SHOWN 8
static void report_const_cycle(Sema *s, ConstRef *const *edges, const uint32_t *comp, uint32_t cid, uint32_t u,
                               uint32_t *queue, uint32_t *parent, uint32_t *seen) {
    AstModule *m = s->m;
    Arena *a = &s->c->arena;
    const VarDecl *head = &m->globals[u]->var;
    size_t qh = 0, qt = 0, k, len = 0;
    uint32_t last = u, x;
    Span at = head->name.span;
    bool found = false;
    StrBuf path;
    Diagnostic *dg;
    uint32_t *rev;
    queue[qt++] = u;
    seen[u] = cid;
    while (qh < qt && !found) {
        x = queue[qh++];
        for (k = 0; k < vec_len(edges[x]); k++) {
            uint32_t v = edges[x][k].index;
            if (v == u) {
                found = true;
                last = x;
                at = edges[x][k].span;
                break;
            }
            if (comp[v] == cid && seen[v] != cid) {
                seen[v] = cid;
                parent[v] = x;
                queue[qt++] = v;
            }
        }
    }
    if (last == u) {
        dg = diag_report(&s->c->diag, DIAG_E0213, at, "constant `%s` is defined in terms of itself", head->name.name);
    } else {
        for (x = last, len = 1; x != u; x = parent[x]) len++;
        rev = ARENA_NEW_ARRAY(a, uint32_t, len);
        for (x = last, k = len; x != u; x = parent[x]) rev[--k] = x;
        rev[0] = u;
        strbuf_init(&path, a);
        for (k = 0; k < len; k++) {
            if (len > CYCLE_SHOWN && k == CYCLE_SHOWN - 2) {
                strbuf_printf(&path, "... (%zu more) -> ", len - (CYCLE_SHOWN - 1));
                k = len - 1;
            }
            strbuf_printf(&path, "%s -> ", m->globals[rev[k]]->var.name.name);
        }
        strbuf_puts(&path, head->name.name);
        dg = diag_report(&s->c->diag, DIAG_E0213, at, "constants defined in terms of each other: %s",
                         strbuf_cstr(&path));
    }
    diag_primary_label(&s->c->diag, dg, "`%s` is needed to compute itself here", head->name.name);
    diag_note(&s->c->diag, dg, head->name.span, "`%s` declared here", head->name.name);
    diag_help(&s->c->diag, dg, "a constant can only use constants whose values do not depend on it");
}

void sema_check_globals(Sema *s) {
    AstModule *m = s->m;
    Arena *a = &s->c->arena;
    size_t n = vec_len(m->globals), i;
    ConstRef **edges;
    uint32_t *idx, *low, *comp, *tstack, *queue, *parent, *seen;
    size_t tlen = 0;
    uint32_t counter = 1, ncomp = 0;
    bool *on, *self, *cyclic;
    uint32_t *order = NULL;
    struct Frame {
        uint32_t node;
        uint32_t next;
    } *stack = NULL;
    Scope *saved_scope = s->scope;
    if (n == 0) return;
    s->scope = s->module_scope;
    s->fn = NULL;
    vec_clear(s->blocks);
    edges = ARENA_NEW_ARRAY(a, ConstRef *, n);
    idx = ARENA_NEW_ARRAY(a, uint32_t, n);
    low = ARENA_NEW_ARRAY(a, uint32_t, n);
    comp = ARENA_NEW_ARRAY(a, uint32_t, n);
    tstack = ARENA_NEW_ARRAY(a, uint32_t, n);
    queue = ARENA_NEW_ARRAY(a, uint32_t, n);
    parent = ARENA_NEW_ARRAY(a, uint32_t, n);
    seen = ARENA_NEW_ARRAY(a, uint32_t, n);
    on = ARENA_NEW_ARRAY(a, bool, n);
    self = ARENA_NEW_ARRAY(a, bool, n);
    cyclic = ARENA_NEW_ARRAY(a, bool, n);
    for (i = 0; i < n; i++) {
        Decl *g = m->globals[i];
        bool entered = g->var.sym && g->var.name.name && scope_lookup_local(s->module_scope, g->var.name.name) == g->var.sym;
        idx[i] = low[i] = comp[i] = seen[i] = 0;
        on[i] = self[i] = cyclic[i] = false;
        edges[i] = entered || !g->var.is_const ? const_refs(s, g->var.init) : NULL;
    }
    /* Tarjan's strongly connected components, iteratively, from every
     * declaration in source order. The post-order checks each declaration
     * after the constants it mentions, and otherwise in source order; a
     * component of several constants, or one mentioning itself, is a cycle
     * (only constants are ever mentioned): one E0213 each, its members are
     * poison. O(declarations + references). */
    for (i = 0; i < n; i++) {
        if (idx[i]) continue;
        {
            struct Frame f0;
            f0.node = (uint32_t)i;
            f0.next = 0;
            vec_push(a, stack, f0);
            idx[i] = low[i] = counter++;
            tstack[tlen++] = (uint32_t)i;
            on[i] = true;
        }
        while (vec_len(stack)) {
            struct Frame *top = &stack[vec_len(stack) - 1];
            uint32_t u = top->node;
            if (top->next < vec_len(edges[u])) {
                uint32_t v = edges[u][top->next++].index;
                if (idx[v] == 0) {
                    struct Frame f;
                    idx[v] = low[v] = counter++;
                    tstack[tlen++] = v;
                    on[v] = true;
                    f.node = v;
                    f.next = 0;
                    vec_push(a, stack, f);
                } else if (on[v]) {
                    if (idx[v] < low[u]) low[u] = idx[v];
                    if (v == u) self[u] = true;
                }
                continue;
            }
            (void)vec_pop(stack);
            vec_push(a, order, u);
            if (vec_len(stack) && low[u] < low[stack[vec_len(stack) - 1].node])
                low[stack[vec_len(stack) - 1].node] = low[u];
            if (low[u] == idx[u]) {
                /* u is the root of a component: the Tarjan stack down to u */
                uint32_t cid = ++ncomp, w;
                bool cycle = self[u] || tstack[tlen - 1] != u;
                do {
                    w = tstack[--tlen];
                    on[w] = false;
                    comp[w] = cid;
                    cyclic[w] = cycle;
                } while (w != u);
                if (cycle && !sema_stop(s)) report_const_cycle(s, edges, comp, cid, u, queue, parent, seen);
            }
        }
    }
    /* dependencies first; a constant on a cycle is poison */
    for (i = 0; i < vec_len(order) && !sema_stop(s); i++) {
        Decl *g = m->globals[order[i]];
        if (cyclic[order[i]]) {
            if (g->var.sym) g->var.sym->type = s->t_poison;
            continue;
        }
        check_global_decl(s, g);
    }
    s->scope = saved_scope;
}
