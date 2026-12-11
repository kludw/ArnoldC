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

/* M4: `I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE args: []str` after
 * IT'S SHOWTIME (sema.h S40): the type must be []str (E0339), optionally
 * with a top-level qualifier like any parameter (`args: const []str`). */
static const Type *main_param_type(Sema *s, Param *p) {
    const Type *want = type_slice(s->c, s->t_str), *t;
    Diagnostic *dg;
    if (!p->type) {
        dg = diag_report(&s->c->diag, DIAG_E0339, p->name.span,
                         "the arguments of `IT'S SHOWTIME` must be declared `%s: []str`",
                         p->name.name ? p->name.name : "args");
        diag_primary_label(&s->c->diag, dg, "no type written");
        diag_help(&s->c->diag, dg, "write `I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE %s: []str`",
                  p->name.name ? p->name.name : "args");
        return s->t_poison;
    }
    /* a parameter like any other: a top-level `const` / `volatile` is allowed */
    t = sema_object_type(s, p->type, "a parameter");
    if (type_is_poison(t) || type_unqual(t) == want) return t;
    dg = diag_report(&s->c->diag, DIAG_E0339, p->type->span,
                     "the arguments of `IT'S SHOWTIME` must be `[]str`, not `%s`", type_name(t));
    diag_primary_label(&s->c->diag, dg, "this is `%s`", type_name(t));
    diag_note(&s->c->diag, dg, span_none(),
              "the program's arguments arrive as one `[]str`; element 0 is the program path, like C's argv");
    diag_help(&s->c->diag, dg, "write `%s: []str`", p->name.name ? p->name.name : "args");
    return s->t_poison;
}

static void build_sig(Sema *s, Decl *d) {
    FuncDecl *f = &d->func;
    FuncSig *sig = ARENA_NEW(&s->c->arena, FuncSig);
    size_t i, n = vec_len(f->params);
    const Type **ps = n ? ARENA_NEW_ARRAY(&s->c->arena, const Type *, n) : NULL;
    bool typed = false;
    for (i = 0; i < n; i++) {
        Param *p = &f->params[i];
        if (d->kind == DECL_MAIN) {
            ps[i] = main_param_type(s, p); /* M4 (S40) */
        } else if (p->type) {
            typed = true;
            if (s->t1_guard) t1_reject_decl(s, p->type->span, "a typed parameter");
            /* M4: a parameter is an object: `const T` / `volatile T` allowed */
            ps[i] = sema_object_type(s, p->type, "a parameter");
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
        const Type *t = sema_type_expr_in(s, f->ret_type, "a return type");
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

void sema_build_sigs(Sema *s) {
    size_t i;
    Scope *saved = s->scope;
    s->scope = s->module_scope; /* array sizes in parameter types see the constants */
    s->fn = NULL;
    for (i = 0; i < vec_len(s->m->decls); i++) build_sig(s, s->m->decls[i]);
    s->scope = saved;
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
    if (m->main) check_main_clash(s);
    else resolve_entry(s);
    collect_globals(s);
}

/* ---- pass 1b: top-level declarations in dependency order ------------------------
 *
 * M3: constants before the declarations that mention them. M4: also global
 * variables, because an initialiser or a type may need a global's TYPE
 * (`&g`, `g.len`, `s: []i32 YOU SET US UP g`). The graph has two nodes per
 * top-level declaration i of n:
 *   D(i) = i        the whole declaration (type and initialiser);
 *   T(i) = n + i    only the declared TYPE of a global written `g: T`.
 * A mention of a constant c is an edge to D(c); of a global g with a written
 * type an edge to T(g) (only its type is needed, so `p: *void YOU SET US
 * UP &q` / `q: *void YOU SET US UP &p` is no cycle); of a global without one
 * an edge to D(g) (its type is its initialiser's). D(g) of a typed global
 * depends on T(g) plus its initialiser's mentions; T(g) on its type's
 * mentions (array sizes). A strongly connected component of several nodes,
 * or a node mentioning itself, is a cycle: E0213, its members poison. */

typedef struct ConstRef {
    uint32_t index; /* node id (D or T, see above) */
    Span span;
} ConstRef;

/* The module-scope constants and globals mentioned by name anywhere in a type
 * expression and / or an expression (array sizes, PUMPING IRON / cast /
 * allocation types included), each once with the span of its first mention,
 * mapped to graph nodes; walked with explicit stacks (types are chains). */
static ConstRef *decl_refs(Sema *s, TypeExpr *te0, Expr *root, size_t n) {
    Arena *a = &s->c->arena;
    Expr **stack = NULL;
    TypeExpr **tstack = NULL;
    ConstRef *refs = NULL;
    size_t i;
    if (root) vec_push(a, stack, root);
    if (te0) vec_push(a, tstack, te0);
    while (vec_len(stack) || vec_len(tstack)) {
        Expr *e;
        if (vec_len(tstack)) {
            TypeExpr *te = vec_pop(tstack);
            while (te) {
                switch (te->kind) {
                case TYPEX_NAME: te = NULL; break;
                case TYPEX_PTR: te = te->ptr.pointee; break;
                case TYPEX_SLICE: te = te->slice.elem; break;
                case TYPEX_QUAL: te = te->qual.base; break;
                case TYPEX_ARRAY:
                    if (te->array.size) vec_push(a, stack, te->array.size);
                    te = te->array.elem;
                    break;
                }
            }
            continue;
        }
        e = vec_pop(stack);
        if (!e) continue;
        switch (e->kind) {
        case EXPR_NAME: {
            Symbol *sym = e->name.name ? scope_lookup_local(s->module_scope, e->name.name) : NULL;
            uint32_t node;
            bool dup = false;
            if (!sym || (sym->kind != SYM_CONST && sym->kind != SYM_GLOBAL)) break;
            node = sym->kind == SYM_GLOBAL && sym->var && sym->var->type ? (uint32_t)(n + sym->index) : sym->index;
            for (i = 0; i < vec_len(refs); i++) dup = dup || refs[i].index == node;
            if (!dup) {
                ConstRef r;
                r.index = node;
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
            if (e->cast.to) vec_push(a, tstack, e->cast.to);
            break;
        case EXPR_CONV:
            vec_push(a, stack, e->conv.operand);
            break;
        case EXPR_CALL:
            for (i = vec_len(e->call.args); i-- > 0;) vec_push(a, stack, e->call.args[i]);
            break;
        case EXPR_INTRINSIC:
            if (e->intrinsic.type_arg) vec_push(a, tstack, e->intrinsic.type_arg);
            for (i = vec_len(e->intrinsic.args); i-- > 0;) vec_push(a, stack, e->intrinsic.args[i]);
            break;
        /* M4 */
        case EXPR_INDEX:
            vec_push(a, stack, e->index.index);
            vec_push(a, stack, e->index.base);
            break;
        case EXPR_SLICE:
            vec_push(a, stack, e->slice.hi);
            vec_push(a, stack, e->slice.lo);
            vec_push(a, stack, e->slice.base);
            break;
        case EXPR_MEMBER:
            vec_push(a, stack, e->member.base);
            break;
        case EXPR_BRACE:
            for (i = vec_len(e->brace.elems); i-- > 0;) vec_push(a, stack, e->brace.elems[i]);
            break;
        case EXPR_SIZEOF:
            if (e->sizeof_.type) vec_push(a, tstack, e->sizeof_.type);
            break;
        case EXPR_ALLOC:
            vec_push(a, stack, e->alloc.count);
            if (e->alloc.type) vec_push(a, tstack, e->alloc.type);
            break;
        default:
            break;
        }
    }
    return refs;
}

/* Check one constant or global declaration at top level. A global with a
 * written type has it already (its T node, resolve_global_type). */
static void check_global_decl(Sema *s, Decl *g) {
    VarDecl *v = &g->var;
    Symbol *sym = v->sym;
    const Type *T = NULL;
    Target t;
    bool bad = false;
    if (v->type) {
        if (!v->is_const && sym && sym->type) T = sym->type; /* resolved by its T node */
        else if (v->is_const) T = sema_value_type(s, v->type, "a constant");
        else T = sema_object_type(s, v->type, "a global variable");
        bad = type_is_poison(T);
    }
    if (v->is_const && T && !bad && !sema_value_t(T)) {
        /* M4: constants stay scalar */
        Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0199, v->type->span,
                                     "constants of type `%s` are not supported yet", type_name(T));
        diag_primary_label(&s->c->diag, dg, "`ICE TO SEE YOU` holds a bool, an integer or a float");
        diag_help(&s->c->diag, dg, "use a global: `HEY CHRISTMAS TREE %s: %s YOU SET US UP ...`",
                  v->name.name ? v->name.name : "x", type_name(T));
        T = s->t_poison;
        bad = true;
    }
    memset(&t, 0, sizeof t);
    t.kind = TGT_INIT;
    t.type = T ? type_unqual(T) : NULL;
    t.span = v->type ? v->type->span : v->name.span;
    t.sym = NULL;
    if (v->init && !bad) {
        const Type *it = sema_const_expr(s, &v->init, T ? &t : NULL);
        if (!T || type_is_poison(it)) T = it;
        if (v->is_const && !v->type && !type_is_poison(T) && !sema_value_t(T)) {
            Diagnostic *dg = diag_report(&s->c->diag, DIAG_E0199, v->init->span,
                                         "constants of type `%s` are not supported yet", type_name(T));
            diag_primary_label(&s->c->diag, dg, "this is `%s`", type_name(T));
            diag_help(&s->c->diag, dg, "use a global: `HEY CHRISTMAS TREE %s YOU SET US UP ...`",
                      v->name.name ? v->name.name : "x");
            T = s->t_poison;
        }
    } else if (!T) {
        T = s->t_int; /* no type, no initialiser: int, zero */
    }
    if (sym) sym->type = T ? T : s->t_poison;
}

/* T(i): the written type of a global (an object type: `const` / `volatile`
 * allowed at the top). */
static void resolve_global_type(Sema *s, Decl *g) {
    VarDecl *v = &g->var;
    if (!v->sym || v->is_const || !v->type) return;
    v->sym->type = sema_object_type(s, v->type, "a global variable");
}

/* E0213 for one strongly connected component of the declaration graph
 * (cycle members marked by comp[] == cid), found when its root `u` is
 * finished: a breadth-first search from u inside the component finds a
 * shortest cycle through u, which the message names (at most CYCLE_SHOWN
 * names: one diagnostic per component however large, linear time overall).
 * `queue` and `parent` are scratch arrays of 2n entries; `seen` holds
 * stamps. Node x names the declaration x % n. */
#define CYCLE_SHOWN 8
static void report_const_cycle(Sema *s, ConstRef *const *edges, const uint32_t *comp, uint32_t cid, uint32_t u,
                               uint32_t *queue, uint32_t *parent, uint32_t *seen, size_t n) {
    AstModule *m = s->m;
    Arena *a = &s->c->arena;
    const VarDecl *head = &m->globals[u % n]->var;
    size_t qh = 0, qt = 0, k, len = 0;
    uint32_t last = u, x;
    Span at = head->name.span;
    bool found = false, all_const = true;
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
        dg = diag_report(&s->c->diag, DIAG_E0213, at,
                         head->is_const ? "constant `%s` is defined in terms of itself"
                                        : "`%s` is defined in terms of itself",
                         head->name.name);
    } else {
        for (x = last, len = 1; x != u; x = parent[x]) len++;
        rev = ARENA_NEW_ARRAY(a, uint32_t, len);
        for (x = last, k = len; x != u; x = parent[x]) rev[--k] = x;
        rev[0] = u;
        for (k = 0; k < len; k++) all_const = all_const && m->globals[rev[k] % n]->var.is_const;
        strbuf_init(&path, a);
        for (k = 0; k < len; k++) {
            if (len > CYCLE_SHOWN && k == CYCLE_SHOWN - 2) {
                strbuf_printf(&path, "... (%zu more) -> ", len - (CYCLE_SHOWN - 1));
                k = len - 1;
            }
            strbuf_printf(&path, "%s -> ", m->globals[rev[k] % n]->var.name.name);
        }
        strbuf_puts(&path, head->name.name);
        dg = diag_report(&s->c->diag, DIAG_E0213, at,
                         all_const ? "constants defined in terms of each other: %s"
                                   : "declarations defined in terms of each other: %s",
                         strbuf_cstr(&path));
    }
    diag_primary_label(&s->c->diag, dg, "`%s` is needed to compute itself here", head->name.name);
    diag_note(&s->c->diag, dg, head->name.span, "`%s` declared here", head->name.name);
    diag_help(&s->c->diag, dg,
              all_const && head->is_const ? "a constant can only use constants whose values do not depend on it"
                                          : "a declaration can only use declarations whose types and values do not "
                                            "depend on it");
}

/* E0341: the global variables, in source order, must fit in
 * TYPE_MAX_STATIC_SIZE together (reported once, at the first global that
 * crosses it). */
static void check_static_size(Sema *s) {
    AstModule *m = s->m;
    uint64_t total = 0;
    size_t i;
    for (i = 0; i < vec_len(m->globals); i++) {
        const VarDecl *v = &m->globals[i]->var;
        const Type *t = v->sym && !v->is_const ? type_unqual(v->sym->type) : NULL;
        Diagnostic *dg;
        if (!t || type_is_poison(t)) continue;
        total += t->size; /* each at most TYPE_MAX_OBJECT_SIZE: no overflow */
        if (total <= TYPE_MAX_STATIC_SIZE) continue;
        dg = diag_report(&s->c->diag, DIAG_E0341, v->type ? v->type->span : v->name.span,
                         "global variables too large: `%s: %s` brings static storage to %llu bytes%s",
                         v->name.name ? v->name.name : "?", type_name(t), (unsigned long long)total,
                         t->size > TYPE_MAX_STATIC_SIZE ? "" : " (with the globals before it)");
        diag_primary_label(&s->c->diag, dg, "more than %llu bytes (1 GiB) of globals in total",
                           (unsigned long long)TYPE_MAX_STATIC_SIZE);
        diag_note(&s->c->diag, dg, span_none(),
                  "globals live in static storage, which the default code model of the targets addresses within "
                  "2 GiB (x86-64) or 4 GiB (arm64) together with the code");
        if (type_is_array(t))
            diag_help(&s->c->diag, dg, "allocate it on the heap: `REMEMBER IT FOR YOU WHOLESALE(%s, %llu)`",
                      type_name(t->elem), (unsigned long long)t->count);
        return;
    }
}

void sema_check_globals(Sema *s) {
    AstModule *m = s->m;
    Arena *a = &s->c->arena;
    size_t n = vec_len(m->globals), nn = 2 * n, i;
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
    edges = ARENA_NEW_ARRAY(a, ConstRef *, nn);
    idx = ARENA_NEW_ARRAY(a, uint32_t, nn);
    low = ARENA_NEW_ARRAY(a, uint32_t, nn);
    comp = ARENA_NEW_ARRAY(a, uint32_t, nn);
    tstack = ARENA_NEW_ARRAY(a, uint32_t, nn);
    queue = ARENA_NEW_ARRAY(a, uint32_t, nn);
    parent = ARENA_NEW_ARRAY(a, uint32_t, nn);
    seen = ARENA_NEW_ARRAY(a, uint32_t, nn);
    on = ARENA_NEW_ARRAY(a, bool, nn);
    self = ARENA_NEW_ARRAY(a, bool, nn);
    cyclic = ARENA_NEW_ARRAY(a, bool, nn);
    for (i = 0; i < nn; i++) {
        idx[i] = low[i] = comp[i] = seen[i] = 0;
        on[i] = self[i] = cyclic[i] = false;
        edges[i] = NULL;
    }
    for (i = 0; i < n; i++) {
        Decl *g = m->globals[i];
        VarDecl *v = &g->var;
        bool entered = v->sym && v->name.name && scope_lookup_local(s->module_scope, v->name.name) == v->sym;
        bool typed_global = !v->is_const && v->type;
        if (!entered && v->is_const) continue; /* a duplicate constant: nobody can mention it */
        if (typed_global) {
            ConstRef self_t;
            edges[n + i] = decl_refs(s, v->type, NULL, n);
            self_t.index = (uint32_t)(n + i);
            self_t.span = v->type->span;
            edges[i] = decl_refs(s, NULL, v->init, n);
            vec_push(a, edges[i], self_t); /* the type before the initialiser */
        } else {
            edges[i] = decl_refs(s, v->type, v->init, n);
        }
    }
    /* Tarjan's strongly connected components, iteratively, from every
     * declaration in source order (its T node right before its D node). The
     * post-order checks each node after the nodes it mentions, and
     * otherwise in source order. O(declarations + references). */
    for (i = 0; i < nn; i++) {
        uint32_t start = (uint32_t)(i % 2 == 0 ? n + i / 2 : i / 2);
        if (idx[start]) continue;
        {
            struct Frame f0;
            f0.node = start;
            f0.next = 0;
            vec_push(a, stack, f0);
            idx[start] = low[start] = counter++;
            tstack[tlen++] = start;
            on[start] = true;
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
                if (cycle && !sema_stop(s)) report_const_cycle(s, edges, comp, cid, u, queue, parent, seen, n);
            }
        }
    }
    /* dependencies first; a declaration on a cycle is poison */
    for (i = 0; i < vec_len(order) && !sema_stop(s); i++) {
        uint32_t x = order[i];
        Decl *g = m->globals[x % n];
        if (cyclic[x] || (x < n && cyclic[n + x])) {
            if (g->var.sym) g->var.sym->type = s->t_poison;
            continue;
        }
        if (x >= n) resolve_global_type(s, g);
        else check_global_decl(s, g);
    }
    s->scope = saved_scope;
    check_static_size(s);
}
